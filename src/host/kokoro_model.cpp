#include "kokoro_model.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#define ORT_API_MANUAL_INIT
#include <onnxruntime_cxx_api.h>
#undef ORT_API_MANUAL_INIT
#include "paths.h"
#include "utf.h"
#include "voice_store.h"

namespace kokoro_sapi::host {

namespace {
// onnxruntime.dll, loaded once from `dir` by its full path, and the ORT C++ API pointed at it. The module is never
// freed: ONNX Runtime's own threads and globals live in it until the process ends.
const OrtApiBase* load_runtime(const std::wstring& dir, std::string& error) {
    static std::mutex mutex;
    static const OrtApiBase* base = nullptr;
    std::lock_guard lock(mutex);
    if (base) return base;
    const std::wstring path = join_path(dir, L"onnxruntime.dll");
    // Its own folder first for what it imports (the Visual C++ runtime beside it), then System32; never the PATH.
    const HMODULE module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) {
        error = "onnxruntime.dll, or one of the Visual C++ runtime DLLs it needs (msvcp140.dll, vcruntime140.dll, "
                "vcruntime140_1.dll), is missing beside " + to_utf8(dir) + " or cannot be loaded (error " +
                std::to_string(GetLastError()) + "); running Setup again repairs them";
        return nullptr;
    }
    using GetApiBase = const OrtApiBase*(ORT_API_CALL*)();
    const auto get_base = reinterpret_cast<GetApiBase>(reinterpret_cast<void*>(GetProcAddress(module, "OrtGetApiBase")));
    const OrtApiBase* b = get_base ? get_base() : nullptr;
    const OrtApi* api = b ? b->GetApi(ORT_API_VERSION) : nullptr;
    if (!api) {
        error = std::string("the onnxruntime.dll beside the host is not ONNX Runtime ") + "1." + std::to_string(ORT_API_VERSION) +
                " or later (" + to_utf8(path) + ")";
        return nullptr;
    }
    Ort::InitApi(api);
    base = b;
    return base;
}

GraphOptimizationLevel graph_level(int level) {
    switch (level) {
    case 1: return GraphOptimizationLevel::ORT_DISABLE_ALL;
    case 3: return GraphOptimizationLevel::ORT_ENABLE_EXTENDED;
    case 4: return GraphOptimizationLevel::ORT_ENABLE_ALL;
    default: return GraphOptimizationLevel::ORT_ENABLE_BASIC;   // 0 (the backend's choice) and 2
    }
}
} // namespace

struct KokoroModel::Impl {
    std::string version;
    int threads = 1;
    std::unique_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> session;
    // Null until load() has the ORT API: destroying even an empty Ort::RunOptions calls into it.
    std::unique_ptr<Ort::RunOptions> run_options;
    std::mutex cancel_mutex;               // cancel and reset set both flags together
    std::atomic<bool> cancelled{false};
    std::string ids_name, style_name, speed_name, audio_name;
    bool speed_is_double = false;
};

KokoroModel::KokoroModel() : impl_(std::make_unique<Impl>()) {}

KokoroModel::~KokoroModel() {
    if (impl_) {   // the ORT objects go before the Env they were made with
        impl_->session.reset();
        impl_->run_options.reset();
        impl_->env.reset();
    }
}

bool KokoroModel::loaded() const { return impl_->session != nullptr; }

std::string KokoroModel::describe() const {
    return "ONNX Runtime " + impl_->version + ", " + std::to_string(impl_->threads) + (impl_->threads == 1 ? " thread" : " threads");
}

bool KokoroModel::load(const std::wstring& model_path, const std::wstring& runtime_dir, const SynthTuning& tuning, std::string& error) {
    if (impl_->session) { error = "the model is already loaded"; return false; }
    if (!file_exists(model_path)) { error = "the Kokoro model is missing: " + to_utf8(model_path); return false; }
    const OrtApiBase* base = load_runtime(runtime_dir, error);
    if (!base) return false;
    try {
        Impl& m = *impl_;
        m.version = base->GetVersionString();
        m.threads = std::max(tuning.threads, 1);
        m.env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_ERROR, "kokoro");
        // ONNX Runtime writes Windows trace events, which Windows may collect for Microsoft, about each model (its file's
        // name, its metadata) and each run. Off from here on. Four are written while the Env is made, before the call can
        // be: the processor and memory, the graphics drivers, and the start and end of registering its CPU library. A
        // trace session that starts later turns them on again (its provider callback) until the next model loads.
        m.env->DisableTelemetryEvents();
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(m.threads);
        options.SetInterOpNumThreads(1);
        options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        options.SetGraphOptimizationLevel(graph_level(tuning.graph_optimization_level));
        if (tuning.cpu_mem_arena) options.EnableCpuMemArena();
        else options.DisableCpuMemArena();
        options.DisableMemPattern();   // every text has its own shapes: a memory pattern would never be reused
        options.DisableProfiling();
        for (const auto& [key, value] : tuning.session_config) options.AddConfigEntry(key.c_str(), value.c_str());
        auto run_options = std::make_unique<Ort::RunOptions>();
        for (const auto& [key, value] : tuning.run_config) run_options->AddConfigEntry(key.c_str(), value.c_str());
        {   // cancel() and reset_cancel() may come from the synthesis thread meanwhile
            std::lock_guard lock(m.cancel_mutex);
            if (m.cancelled) run_options->SetTerminate();
            m.run_options = std::move(run_options);
        }
        auto session = std::make_unique<Ort::Session>(*m.env, model_path.c_str(), options);

        Ort::AllocatorWithDefaultOptions allocator;
        for (size_t i = 0; i < session->GetInputCount(); ++i) {
            const std::string name = session->GetInputNameAllocated(i, allocator).get();
            const auto type = session->GetInputTypeInfo(i).GetTensorTypeAndShapeInfo().GetElementType();
            if (name == "input_ids" || name == "tokens") {
                if (type != ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64) { error = "the model's " + name + " input is not int64"; return false; }
                m.ids_name = name;
            } else if (name == "style" || name == "ref_s") {
                if (type != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) { error = "the model's " + name + " input is not float32"; return false; }
                m.style_name = name;
            } else if (name == "speed") {
                if (type != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT && type != ONNX_TENSOR_ELEMENT_DATA_TYPE_DOUBLE) {
                    error = "the model's speed input is neither float32 nor float64";
                    return false;
                }
                m.speed_is_double = type == ONNX_TENSOR_ELEMENT_DATA_TYPE_DOUBLE;
                m.speed_name = name;
            } else {
                error = "the model has an input this host does not know: " + name;
                return false;
            }
        }
        if (m.ids_name.empty() || m.style_name.empty() || m.speed_name.empty()) {
            error = "the model lacks one of its inputs (input_ids or tokens, style, speed)";
            return false;
        }
        if (session->GetOutputCount() < 1) { error = "the model has no output"; return false; }
        m.audio_name = session->GetOutputNameAllocated(0, allocator).get();
        if (session->GetOutputTypeInfo(0).GetTensorTypeAndShapeInfo().GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
            error = "the model's first output (" + m.audio_name + ") is not float32 audio";
            return false;
        }
        m.session = std::move(session);
        return true;
    } catch (const Ort::Exception& e) {
        error = std::string("ONNX Runtime could not load the model: ") + e.what();
    } catch (const std::exception& e) {
        error = std::string("loading the model failed: ") + e.what();
    }
    impl_->session.reset();
    return false;
}

void KokoroModel::cancel() {
    std::lock_guard lock(impl_->cancel_mutex);
    impl_->cancelled = true;
    if (impl_->run_options) impl_->run_options->SetTerminate();
}

void KokoroModel::reset_cancel() {
    std::lock_guard lock(impl_->cancel_mutex);
    if (impl_->run_options) impl_->run_options->UnsetTerminate();
    impl_->cancelled = false;
}

KokoroModel::Result KokoroModel::run(const std::vector<int64_t>& ids, const float* style, float speed, std::vector<float>& audio,
                                     std::string& error) {
    Impl& m = *impl_;
    audio.clear();
    if (!m.session) { error = "the model is not loaded"; return Result::error; }
    if (m.cancelled) return Result::cancelled;
    try {
        const Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const int64_t ids_shape[2] = {1, static_cast<int64_t>(ids.size())};
        const int64_t style_shape[2] = {1, static_cast<int64_t>(kStyleDim)};
        const int64_t speed_shape[1] = {1};
        float speed_f = speed;
        double speed_d = speed;
        Ort::Value inputs[3] = {
            Ort::Value::CreateTensor<int64_t>(memory, const_cast<int64_t*>(ids.data()), ids.size(), ids_shape, 2),
            Ort::Value::CreateTensor<float>(memory, const_cast<float*>(style), kStyleDim, style_shape, 2),
            m.speed_is_double ? Ort::Value::CreateTensor<double>(memory, &speed_d, 1, speed_shape, 1)
                              : Ort::Value::CreateTensor<float>(memory, &speed_f, 1, speed_shape, 1),
        };
        const char* input_names[3] = {m.ids_name.c_str(), m.style_name.c_str(), m.speed_name.c_str()};
        const char* output_names[1] = {m.audio_name.c_str()};
        std::vector<Ort::Value> outputs = m.session->Run(*m.run_options, input_names, inputs, 3, output_names, 1);
        if (outputs.empty() || !outputs[0].IsTensor()) { error = "the model gave no audio tensor"; return Result::error; }
        const size_t count = outputs[0].GetTensorTypeAndShapeInfo().GetElementCount();
        const float* samples = outputs[0].GetTensorData<float>();
        audio.assign(samples, samples + count);
        return m.cancelled ? Result::cancelled : Result::ok;
    } catch (const Ort::Exception& e) {
        if (m.cancelled) return Result::cancelled;   // the run ended on the terminate flag
        error = std::string("ONNX Runtime: ") + e.what();
    } catch (const std::exception& e) {
        if (m.cancelled) return Result::cancelled;
        error = std::string("the inference failed: ") + e.what();
    }
    audio.clear();
    return Result::error;
}

} // namespace kokoro_sapi::host
