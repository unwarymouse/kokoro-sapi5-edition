// Add voice and Remove voice (added_voices.h).
#include "added_voices.h"
#include <bcrypt.h>
#include <objbase.h>
#include <shellapi.h>
#include <algorithm>
#include <exception>
#include <iterator>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>
#include <miniz.h>
#include "paths.h"
#include "utf.h"
#include "voice_catalogue.h"

namespace kokoro_sapi::settings {

namespace {
constexpr unsigned long long kMaxModelBytes = 1ull << 31;   // Kokoro's model is 326 MB
constexpr unsigned long long kMaxSmallBytes = 4ull << 20;   // the style table (522 KB) and the model card
constexpr DWORD kCheckMs = 120000;                          // the host's trial of the voice: about 2 s
constexpr DWORD kTurnMs = 120000;                           // for another add or remove on this computer to end
constexpr const wchar_t* kExtensions[] = {L".onnx", L".bin", L".MODEL_CARD"};   // the card may be missing
constexpr wchar_t kNotAZip[] = L"This file is no zip file, or it is damaged.";
constexpr wchar_t kNoVoice[] = L"This zip holds no Kokoro voice: no .onnx file with a .bin file of the same name beside it.";

struct CloseFile { void operator()(void* h) const { CloseHandle(h); } };
using File = std::unique_ptr<void, CloseFile>;
File file_or_null(HANDLE h) { return File(h == INVALID_HANDLE_VALUE ? nullptr : h); }

std::wstring windows_message(DWORD code) {
    wchar_t text[512] = {};
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, text, 512, nullptr);
    while (n > 0 && (text[n - 1] <= L' ' || text[n - 1] == L'.')) --n;
    return n ? std::wstring(text, n) : L"Windows error " + std::to_wstring(code);
}

std::wstring last_part(const std::wstring& path) { return path.substr(path.find_last_of(L"\\/") + 1); }

// A zip open for reading through miniz.
class Zip {
public:
    ~Zip() { if (open_) mz_zip_reader_end(&zip_); }
    bool open(const std::wstring& path, std::wstring& error) {
        file_ = file_or_null(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr));
        LARGE_INTEGER size{};
        if (!file_ || !GetFileSizeEx(file_.get(), &size)) {
            error = L"The file could not be opened: " + windows_message(GetLastError()) + L".";
            return false;
        }
        mz_zip_zero_struct(&zip_);
        zip_.m_pRead = read;
        zip_.m_pIO_opaque = file_.get();
        open_ = mz_zip_reader_init(&zip_, static_cast<mz_uint64>(size.QuadPart), 0) != 0;
        if (!open_) error = kNotAZip;
        return open_;
    }
    mz_zip_archive* get() { return &zip_; }
    // The names of its files, '/' between folders, by index; a folder's name is empty.
    std::vector<std::string> names() {
        std::vector<std::string> out(mz_zip_reader_get_num_files(&zip_));
        for (size_t i = 0; i < out.size(); ++i) {
            mz_zip_archive_file_stat stat;
            if (!mz_zip_reader_file_stat(&zip_, static_cast<mz_uint>(i), &stat) || stat.m_is_directory) continue;
            out[i] = stat.m_filename;
            std::replace(out[i].begin(), out[i].end(), '\\', '/');
        }
        return out;
    }
private:
    static size_t read(void* file, mz_uint64 at, void* buffer, size_t bytes) {
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(at);
        ov.OffsetHigh = static_cast<DWORD>(at >> 32);
        DWORD n = 0;
        return ReadFile(file, buffer, static_cast<DWORD>(bytes), &n, &ov) ? n : 0;
    }
    File file_;
    mz_zip_archive zip_{};
    bool open_ = false;
};

int index_of(const std::vector<std::string>& names, const std::string& name) {
    const auto it = std::find(names.begin(), names.end(), name);
    return it == names.end() ? -1 : static_cast<int>(it - names.begin());
}

// The voices in the zip, as the names of their .onnx files without the extension ("am_x/am_x"). Not the companions a Mac
// adds when it zips a folder ("__MACOSX/am_x/._am_x.onnx").
std::vector<std::string> stems(const std::vector<std::string>& names) {
    std::vector<std::string> out;
    for (const std::string& n : names) {
        if (n.size() <= 5 || !n.ends_with(".onnx") || n.compare(n.find_last_of('/') + 1, 2, "._") == 0) continue;
        std::string stem = n.substr(0, n.size() - 5);
        if (index_of(names, stem + ".bin") >= 0) out.push_back(std::move(stem));
    }
    return out;
}

std::wstring id_of(const std::string& stem) { return to_utf16(stem.substr(stem.find_last_of('/') + 1)); }

struct Sink { HANDLE file; const std::atomic<bool>* cancel; DWORD error; };
size_t write_out(void* opaque, mz_uint64, const void* data, size_t bytes) {   // miniz writes in order
    auto* sink = static_cast<Sink*>(opaque);
    DWORD n = 0;
    if (*sink->cancel) return 0;
    if (!WriteFile(sink->file, data, static_cast<DWORD>(bytes), &n, nullptr)) sink->error = GetLastError();
    return n;
}

// Whether the folder is a junction or a symbolic link: what it shows belongs to another place.
bool is_link(const std::wstring& folder) {
    WIN32_FIND_DATAW found{};
    const HANDLE find = FindFirstFileW(folder.c_str(), &found);
    if (find == INVALID_HANDLE_VALUE) return false;
    FindClose(find);
    return (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(found.dwReserved0);
}

// The folder's files, and then the folder. It must hold no folders of its own (has_subfolder): no voice has any. Of a
// link only the link goes, never the files it leads to.
DWORD delete_folder(const std::wstring& folder) {
    if (is_link(folder)) return RemoveDirectoryW(folder.c_str()) ? DWORD{ERROR_SUCCESS} : GetLastError();
    WIN32_FIND_DATAW found{};
    DWORD error = ERROR_SUCCESS;
    const HANDLE find = FindFirstFileW(join_path(folder, L"*").c_str(), &found);
    if (find == INVALID_HANDLE_VALUE) return GetLastError();
    do {
        if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const std::wstring file = join_path(folder, found.cFileName);
        if (found.dwFileAttributes & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!DeleteFileW(file.c_str())) error = GetLastError();
    } while (FindNextFileW(find, &found));
    FindClose(find);
    if (GetFileAttributesW(folder.c_str()) & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(folder.c_str(), FILE_ATTRIBUTE_NORMAL);   // Explorer sets it on some
    if (!RemoveDirectoryW(folder.c_str()) && error == ERROR_SUCCESS) error = GetLastError();
    return error;
}

bool has_subfolder(const std::wstring& folder) {
    if (is_link(folder)) return false;   // only the link is ever moved or deleted
    WIN32_FIND_DATAW found{};
    const HANDLE find = FindFirstFileW(join_path(folder, L"*").c_str(), &found);
    if (find == INVALID_HANDLE_VALUE) return false;
    bool any = false;
    do {
        const std::wstring name = found.cFileName;
        any = any || ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && name != L"." && name != L"..");
    } while (FindNextFileW(find, &found));
    FindClose(find);
    return any;
}

// A host that is loading the voice's model holds the file for about a second, and the folder with it.
DWORD move_folder(const std::wstring& from, const std::wstring& to) {
    for (int i = 0;; ++i) {
        if (MoveFileExW(from.c_str(), to.c_str(), 0)) return ERROR_SUCCESS;
        const DWORD error = GetLastError();
        if (i >= 20 || (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION)) return error;
        Sleep(250);
    }
}

// Names no voice id can have, so that the catalogue never shows them.
std::wstring aside(const std::wstring& voices_dir, const wchar_t* what, const std::wstring& id) {
    return join_path(voices_dir, L"." + std::wstring(what) + L"-" + id + L"-" + std::to_wstring(GetCurrentProcessId()));
}

// One add or remove at a time on this computer: each begins with sweep(), which must not meet another's folders.
class Turn {
public:
    Turn() : mutex_(CreateMutexW(nullptr, FALSE, L"Global\\KokoroTTS.SAPI.Voices")) {
        if (!mutex_) { error_ = GetLastError(); return; }
        const DWORD wait = WaitForSingleObject(mutex_.get(), kTurnMs);
        held_ = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
        if (!held_) error_ = wait == WAIT_TIMEOUT ? DWORD{ERROR_BUSY} : GetLastError();
    }
    ~Turn() { if (held_) ReleaseMutex(mutex_.get()); }
    Turn(const Turn&) = delete;
    Turn& operator=(const Turn&) = delete;
    DWORD error() const { return error_; }
private:
    File mutex_;
    bool held_ = false;
    DWORD error_ = ERROR_SUCCESS;
};

std::vector<std::wstring> folders_like(const std::wstring& voices_dir, const wchar_t* pattern) {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW found{};
    const HANDLE find = FindFirstFileW(join_path(voices_dir, pattern).c_str(), &found);
    if (find == INVALID_HANDLE_VALUE) return names;
    do {
        if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) names.push_back(found.cFileName);
    } while (FindNextFileW(find, &found));
    FindClose(find);
    return names;
}

// What an add or a remove that was cut off (a crash, the power) left behind. A voice that was moved aside to be replaced
// and whose successor never came goes back to its place. Only under a Turn.
void sweep(const std::wstring& voices_dir) {
    constexpr size_t kPrefix = std::size(L".replacing-") - 1;
    for (const std::wstring& name : folders_like(voices_dir, L".replacing-*")) {
        const std::wstring id = name.substr(kPrefix, name.find_last_of(L'-') - kPrefix);
        if (name.find_last_of(L'-') < kPrefix || !valid_added_id(id)) continue;
        const std::wstring folder = join_path(voices_dir, name), target = join_path(voices_dir, id);
        if (directory_exists(target)) delete_folder(folder);
        else move_folder(folder, target);   // when that fails it stays, for the next time
    }
    for (const wchar_t* pattern : {L".adding-*", L".removing-*"})
        for (const std::wstring& name : folders_like(voices_dir, pattern)) delete_folder(join_path(voices_dir, name));
}

struct CloseHash { void operator()(void* h) const { BCryptDestroyHash(h); } };

// The SHA-256 of an open file from its start, as hex; its bytes are written to `out` on the way unless that is null.
std::wstring hash_file(HANDLE file, HANDLE out, DWORD& error) {
    const auto failed = [&error](DWORD code) { error = code; return std::wstring(); };
    BCRYPT_HASH_HANDLE raw = nullptr;
    if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &raw, nullptr, 0, nullptr, 0, 0) != 0) return failed(ERROR_GEN_FAILURE);
    const std::unique_ptr<void, CloseHash> hash(raw);
    std::vector<unsigned char> buffer(1 << 20);
    if (!SetFilePointerEx(file, LARGE_INTEGER{}, nullptr, FILE_BEGIN)) return failed(GetLastError());
    for (;;) {
        DWORD n = 0, written = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &n, nullptr)) return failed(GetLastError());
        if (n == 0) break;
        if (BCryptHashData(raw, buffer.data(), n, 0) != 0) return failed(ERROR_GEN_FAILURE);
        if (out && !WriteFile(out, buffer.data(), n, &written, nullptr)) return failed(GetLastError());
    }
    unsigned char bytes[32]{};
    if (BCryptFinishHash(raw, bytes, sizeof bytes, 0) != 0) return failed(ERROR_GEN_FAILURE);
    constexpr wchar_t kHex[] = L"0123456789abcdef";
    std::wstring hex;
    for (const unsigned char b : bytes) { hex += kHex[b >> 4]; hex += kHex[b & 15]; }
    error = ERROR_SUCCESS;
    return hex;
}

// Open for reading; nobody can write to it, rename it or delete it until it is closed.
File open_held(const std::wstring& path) {
    return file_or_null(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
}

// Copies `from` to the new file `to`. A file with another hash is refused before a byte of it is written: it may be one
// that only an administrator can read.
DWORD copy_checked(const std::wstring& from, const std::wstring& to, const std::wstring& hash) {
    const File in = open_held(from);
    if (!in) return GetLastError();
    DWORD error = ERROR_SUCCESS;
    const std::wstring before = hash_file(in.get(), nullptr, error);
    if (error != ERROR_SUCCESS) return error;
    if (before != hash) return ERROR_FILE_INVALID;
    const File out = file_or_null(CreateFileW(to.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!out) return GetLastError();
    const std::wstring copied = hash_file(in.get(), out.get(), error);
    if (error != ERROR_SUCCESS) return error;
    return copied == hash ? DWORD{ERROR_SUCCESS} : DWORD{ERROR_FILE_INVALID};
}

// `exe --check-voice <folder>`: empty when the voice speaks, else the sentence that says why not.
std::wstring try_voice(const std::wstring& exe, const std::wstring& folder, const std::wstring& staging, const std::atomic<bool>& cancel) {
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    const File said = file_or_null(CreateFileW(join_path(staging, L"check.txt").c_str(), GENERIC_READ | GENERIC_WRITE,
                                               FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdError = si.hStdOutput = said.get();
    PROCESS_INFORMATION pi{};
    std::wstring command = L"\"" + exe + L"\" --check-voice \"" + folder + L"\"";
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return L"The voice could not be tried: " + windows_message(GetLastError()) + L".";
    const File process(pi.hProcess), thread(pi.hThread);
    const ULONGLONG until = GetTickCount64() + kCheckMs;
    while (WaitForSingleObject(pi.hProcess, 100) == WAIT_TIMEOUT) {
        if (!cancel && GetTickCount64() < until) continue;
        TerminateProcess(pi.hProcess, 1);   // our own child
        WaitForSingleObject(pi.hProcess, 5000);
        return cancel ? L"Stopped." : L"This voice does not work with Kokoro TTS: it did not answer.";
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (code == 0) return {};
    char text[2048] = {};
    DWORD n = 0;
    if (said) {
        SetFilePointer(said.get(), 0, nullptr, FILE_BEGIN);
        if (!ReadFile(said.get(), text, sizeof text - 1, &n, nullptr)) n = 0;
    }
    return L"This voice does not work with Kokoro TTS: " +
           (n ? to_utf16(std::string(text, n)) : L"the trial ended with code " + std::to_wstring(code)) + L".";
}

// A new folder in %TEMP%; empty when none can be made.
std::wstring make_staging() {
    wchar_t temp[MAX_PATH + 1] = {};
    const DWORD n = GetTempPathW(MAX_PATH + 1, temp);
    if (n == 0 || n > MAX_PATH) return {};
    const std::wstring dir = join_path(temp, L"KokoroTTS-voice-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    return CreateDirectoryW(dir.c_str(), nullptr) ? dir : std::wstring();
}
} // namespace

std::wstring voice_in_zip(const std::wstring& zip_path, std::wstring& error) {
    Zip zip;
    if (!zip.open(zip_path, error)) return {};
    const std::vector<std::string> found = stems(zip.names());
    if (found.empty()) {
        error = kNoVoice;
        return {};
    }
    if (found.size() > 1) {
        error = L"This zip holds more than one voice. Add them one at a time.";
        return {};
    }
    const std::wstring id = id_of(found[0]);
    if (!valid_added_id(id)) {
        error = L"The voice's name, " + id + L", is not one Kokoro TTS can use. It must start with the language and the gender, such as am_ for an "
                L"American man or bf_ for a British woman, and have only lower case letters, digits and underscores.";
        return {};
    }
    return id;
}

bool unpack_voice(const std::wstring& zip_path, const std::wstring& id, const std::wstring& staging, const std::atomic<bool>& cancel,
                  std::wstring& error) {
    Zip zip;
    if (!zip.open(zip_path, error)) return false;
    const std::vector<std::string> names = zip.names();
    const std::vector<std::string> found = stems(names);
    if (found.size() != 1 || id_of(found[0]) != id) {
        error = kNoVoice;
        return false;
    }
    const std::wstring folder = join_path(staging, id);
    if (!CreateDirectoryW(folder.c_str(), nullptr)) {
        error = L"The voice could not be unpacked: " + windows_message(GetLastError()) + L".";
        return false;
    }
    for (const std::string extension : {".onnx", ".bin", ".MODEL_CARD"}) {
        const int index = index_of(names, found[0] + extension);
        if (index < 0) continue;   // the card: stems() saw the others
        mz_zip_archive_file_stat stat;
        if (!mz_zip_reader_file_stat(zip.get(), static_cast<mz_uint>(index), &stat)) {
            error = kNotAZip;
            return false;
        }
        if (stat.m_uncomp_size > (extension == ".onnx" ? kMaxModelBytes : kMaxSmallBytes)) {
            error = L"A file in this zip is too large for a Kokoro voice.";
            return false;
        }
        const std::wstring name = id + to_utf16(extension);
        const File out = file_or_null(CreateFileW(join_path(folder, name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        Sink sink{out.get(), &cancel, out ? DWORD{ERROR_SUCCESS} : GetLastError()};
        if (out && mz_zip_reader_extract_to_callback(zip.get(), static_cast<mz_uint>(index), write_out, &sink, 0)) continue;   // checks the CRC too
        if (cancel) error.clear();
        else if (sink.error) error = L"The voice could not be unpacked: " + windows_message(sink.error) + L".";
        else error = L"This zip file is damaged: " + name + L" could not be unpacked.";
        return false;
    }
    return true;
}

bool StagedVoice::hold(const std::wstring& folder, std::wstring& error) {
    const std::wstring id = last_part(folder);
    hashes.clear();
    for (size_t i = 0; i < std::size(kExtensions); ++i) {
        const std::wstring path = join_path(folder, id + kExtensions[i]);
        if (i > 0) hashes += L',';
        if (i == 2 && !file_exists(path)) continue;   // no card
        File file = open_held(path);
        DWORD code = file ? DWORD{ERROR_SUCCESS} : GetLastError();
        if (file) hashes += hash_file(file.get(), nullptr, code);
        if (code != ERROR_SUCCESS) {
            error = L"The unpacked voice could not be read: " + windows_message(code) + L".";
            return false;
        }
        files_.emplace_back(file.release(), &CloseHandle);
    }
    return true;
}

DWORD install_voice(const std::wstring& staged_folder, const std::wstring& hashes, const std::wstring& voices_dir) {
    const std::wstring id = last_part(staged_folder);
    if (!valid_added_id(id) || voices_dir.empty()) return ERROR_INVALID_NAME;
    const size_t first = hashes.find(L','), second = first == std::wstring::npos ? first : hashes.find(L',', first + 1);
    if (second == std::wstring::npos) return ERROR_INVALID_PARAMETER;
    const std::wstring expected[] = {hashes.substr(0, first), hashes.substr(first + 1, second - first - 1), hashes.substr(second + 1)};
    if (!ensure_directory(voices_dir)) return ERROR_PATH_NOT_FOUND;
    const Turn turn;
    if (turn.error() != ERROR_SUCCESS) return turn.error();
    sweep(voices_dir);
    const std::wstring target = join_path(voices_dir, id), fresh = aside(voices_dir, L"adding", id), old = aside(voices_dir, L"replacing", id);
    const bool replace = directory_exists(target);
    if (replace && has_subfolder(target)) return ERROR_DIR_NOT_EMPTY;
    if (!CreateDirectoryW(fresh.c_str(), nullptr)) return GetLastError();
    DWORD error = ERROR_SUCCESS;
    for (size_t i = 0; i < std::size(kExtensions) && error == ERROR_SUCCESS; ++i) {
        const std::wstring name = id + kExtensions[i];
        if (i == 2 && expected[i].empty()) continue;   // no card
        // Copied, not moved: a moved file would keep the temporary folder's permissions, and other users could not read it.
        error = copy_checked(join_path(staged_folder, name), join_path(fresh, name), expected[i]);
    }
    if (error == ERROR_SUCCESS && replace) error = move_folder(target, old);
    if (error == ERROR_SUCCESS) {
        error = move_folder(fresh, target);
        if (error != ERROR_SUCCESS && replace) move_folder(old, target);   // the voice that was there
    }
    if (error != ERROR_SUCCESS) delete_folder(fresh);
    else if (replace) delete_folder(old);   // what stays, the next add sweeps
    return error;
}

DWORD remove_voice(const std::wstring& id, const std::wstring& voices_dir) {
    if (!valid_added_id(id) || voices_dir.empty()) return ERROR_INVALID_NAME;
    const Turn turn;
    if (turn.error() != ERROR_SUCCESS) return turn.error();
    sweep(voices_dir);
    const std::wstring target = join_path(voices_dir, id), old = aside(voices_dir, L"removing", id);
    if (!directory_exists(target)) return ERROR_SUCCESS;
    if (has_subfolder(target)) return ERROR_DIR_NOT_EMPTY;
    if (const DWORD error = move_folder(target, old)) return error;   // whole or not at all
    return delete_folder(old);
}

std::wstring own_voices_dir() { return added_voices_dir(module_directory(nullptr)); }   // beside bin, as it is beside model

template <typename Work>
bool VoiceJob::start(Work work, HWND notify, UINT done_message) {
    cancel_ = false;
    result_ = Result{};
    try {
        thread_ = std::thread([this, work, notify, done_message] {
            const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);   // ShellExecuteEx asks for it
            try {
                result_ = work();
            } catch (const std::exception& e) {
                result_ = Result{false, L"That failed: " + to_utf16(e.what()) + L"."};
            }
            if (SUCCEEDED(com)) CoUninitialize();
            PostMessageW(notify, done_message, 0, 0);
        });
    } catch (const std::system_error&) {
        return false;
    }
    return true;
}

bool VoiceJob::add(const std::wstring& zip_path, const std::wstring& id, const std::wstring& host_exe, HWND notify, UINT done_message) {
    if (running()) return false;
    adding_ = true;
    id_ = id;
    const HWND owner = GetAncestor(notify, GA_ROOT);
    return start([this, zip_path, host_exe, owner] { return run_add(zip_path, host_exe, owner); }, notify, done_message);
}

bool VoiceJob::remove(const std::wstring& id, HWND notify, UINT done_message) {
    if (running()) return false;
    adding_ = false;
    id_ = id;
    const HWND owner = GetAncestor(notify, GA_ROOT);
    return start([this, owner] { return run_elevated(L"--remove-voice " + id_, owner, L"The voice could not be removed: "); }, notify, done_message);
}

VoiceJob::Result VoiceJob::run_add(const std::wstring& zip_path, const std::wstring& host_exe, HWND owner) {
    const std::wstring staging = make_staging();
    if (staging.empty()) return {false, L"The voice could not be unpacked: no temporary folder could be made."};
    const std::wstring folder = join_path(staging, id_);
    Result r;
    {   // what is tried is what is installed: the files are held from before the trial until the elevated copy is done
        StagedVoice staged;
        if (unpack_voice(zip_path, id_, staging, cancel_, r.error) && staged.hold(folder, r.error)) {
            r.error = try_voice(host_exe, folder, staging, cancel_);
            if (r.error.empty() && !cancel_)
                r = run_elevated(L"--install-voice \"" + folder + L"\" --voice-hashes " + staged.hashes, owner, L"The voice could not be added: ");
        }
    }
    if (directory_exists(folder)) delete_folder(folder);
    delete_folder(staging);
    return r;
}

// This program again, with the administrator's rights, hidden; its exit code is a Windows error code.
VoiceJob::Result VoiceJob::run_elevated(const std::wstring& arguments, HWND owner, const wchar_t* failed) {
    std::wstring exe(32768, L'\0');
    exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof info;
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    info.hwnd = owner;
    info.lpVerb = L"runas";
    info.lpFile = exe.c_str();
    info.lpParameters = arguments.c_str();
    info.nShow = SW_HIDE;
    if (!ShellExecuteExW(&info) || !info.hProcess) {
        const DWORD error = GetLastError();
        return {false, error == ERROR_CANCELLED ? std::wstring() : failed + windows_message(error) + L"."};
    }
    const File process(info.hProcess);
    WaitForSingleObject(info.hProcess, INFINITE);
    DWORD code = ERROR_GEN_FAILURE;
    GetExitCodeProcess(info.hProcess, &code);
    return {code == ERROR_SUCCESS, code == ERROR_SUCCESS ? std::wstring() : failed + windows_message(code) + L"."};
}

VoiceJob::Result VoiceJob::finish() {
    if (thread_.joinable()) thread_.join();
    return std::move(result_);
}

void VoiceJob::stop() {
    cancel_ = true;
    if (thread_.joinable()) thread_.join();
}

} // namespace kokoro_sapi::settings
