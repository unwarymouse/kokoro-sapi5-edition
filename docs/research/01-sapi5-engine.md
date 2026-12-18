# 01 - Writing a third-party SAPI 5 TTS engine (in-process COM DLL): facts for the implementer

Research date: 2026-10-25 (every "current" statement is as of this date).
Machine used for all measurements: Windows 10 Pro 10.0.19045 x64, `sapi.dll` 5.3.24006.00 (64-bit in `System32\Speech\Common`, 32-bit in `SysWOW64\Speech\Common`), Visual Studio 2026 Community 18.7 (MSVC 14.51), Windows SDK 10.0.26100.0. Installed SAPI voices on it: IVONA 2 Brian OEM (NextUp, the reference for the "Settings..." button) and Microsoft David/Zira/Hazel Desktop.

No product code was written. To stop guessing, a **throwaway probe** (a 413-line raw-COM SAPI engine that logs everything SAPI hands it, a 335-line test client and six short PowerShell drivers, built for x86 and x64) was written and run; it lives in `research\sapi-probe\` (see Appendix A). It is research tooling, not part of the product, and can be deleted. Everything it showed is tagged **[EMP]**.

Evidence tags used below:

- **[HDR]** read in the Windows SDK 10.0.26100.0 headers (`sapi.h`, `sapiddk.h`, `sphelper.h`, `sperror.h`, `spuihelp.h`) installed on this machine.
- **[DOC]** stated by a Microsoft Learn / MSDN page (URL in Sources).
- **[EMP]** measured on this machine with the probe, with the registry, or with PowerShell (reproducible with `research\sapi-probe`).
- **[SRC]** read in the source of a reference implementation (repo + file given).
- **[2nd]** read on a web page, README or issue and not tested here.
- **UNVERIFIED** = inference or something that could not be confirmed.

---

## 0. Decision-relevant summary

1. **An engine is one COM class** implementing `ISpTTSEngine` + `ISpObjectWithToken`; the same class may also implement `ISpTokenUI` (IVONA does exactly this: one CLSID is both the engine and the `UI\EngineProperties` object). Raw COM is enough; no ATL, no IDL, no type library. Only `DllGetClassObject` and `DllCanUnloadNow` are needed to work; `DllRegisterServer`/`DllUnregisterServer` are optional conveniences. [EMP, SRC]
2. **`ThreadingModel=Both` is the only value that works in every client.** Measured: `Apartment` fails in MTA clients, `Free` fails in STA clients, `Neutral` fails in both, and a missing value fails in MTA clients - the failures surface as `Speak` = `0x8000FFFF` (E_UNEXPECTED) plus COM probing the object for `IMarshal` and friends - because `ISpTTSEngine` is a `[local]` interface with no proxy/stub, so COM cannot marshal it. IVONA 2 on this machine and every reference implementation except one register `Both`; the exception (Lej77's Rust/Piper engine) registers `Apartment` and therefore fails in MTA clients (section 3.1). [EMP, SRC]
3. **Threads:** the engine is created, `SetObjectToken`ed and asked `GetOutputFormat` on the *client's* thread; an asynchronous `Speak` (the normal case) runs on a SAPI-owned **MTA worker thread** (one per `ISpVoice`), a synchronous one on the caller's own thread; `GetOutputFormat`/`GetObjectToken` can be called on the client thread *while* `Speak` is running on the worker. The engine must be thread-safe, apartment-agnostic, and must not keep thread-affine state. [EMP]
4. **Per-user (HKCU) voice tokens: NO.** Two independent blockers, both measured: (a) the standard voice enumeration (`SPCAT_VOICES` = HKLM) never lists a token that exists only under `HKCU\SOFTWARE\Microsoft\Speech\Voices\Tokens` (`SpVoice.GetVoices()` and `System.Speech` both ignore it; only an explicit HKCU category id lists it); (b) SAPI **refuses to instantiate** a token from HKCU unless its CLSID is whitelisted in `HKLM\SOFTWARE\Microsoft\Speech\UserTokens` (`E_ACCESSDENIED` 0x80070005; `SPREG_SAFE_USER_TOKENS` in `sapi.h`). The whitelist holds only SAPI's own audio/lexicon classes. So the token must be written to HKLM (elevated installer), in both registry views. [EMP, HDR]
5. **OneCore / Narrator:** (a) **Classic SAPI 5 category (`HKLM\...\Speech\Voices`): yes, Narrator uses it** - Microsoft's Narrator guide says Narrator works with SAPI 5 synthesizers and installed voices appear in its voice list; a third-party Piper SAPI engine reports its voice listed in Narrator's "Choose a voice"; NaturalVoiceSAPIAdapter's token enumerator switches off its local natural voices inside `Narrator.exe`/`SystemSettings.exe` on Windows 11 22H2+ because those processes load SAPI token enumerators and ship their own Speech SDK copy. (b) **`Speech_OneCore` / WinRT `SpeechSynthesizer`: no** - the Microsoft documentation for `SpeechSynthesizer` limits it to voices signed by Microsoft. No evidence anywhere that a third-party token in `Speech_OneCore` is loaded by Narrator or by Settings > Speech. Keep OneCore out of scope (design spec item 6.4 can be closed as "no"). The native `Narrator.exe` on this machine is 64-bit only (no SysWOW64 copy), so Narrator needs the 64-bit engine. [DOC, 2nd, SRC, EMP]
6. **"Settings..." button:** enabled iff `<token>\UI\EngineProperties` exists with a `CLSID` value naming a class that implements `ISpTokenUI` and answers `IsUISupported(L"EngineProperties")` with `*pfSupported = TRUE`. **It does not have to be a separate CLSID** (IVONA reuses the engine CLSID). SAPI creates a **fresh instance of that class for every `IsUISupported` and every `DisplayUI` call** and does not call `SetObjectToken` on it - the voice's token arrives as the `pToken` parameter. `DisplayUI` is synchronous (the caller blocks until it returns). The Speech control panel ("Text to Speech") is `rundll32.exe shell32.dll,Control_RunDLL ...\System32\Speech\SpeechUX\sapi.cpl` - the **64-bit** `sapi.cpl`, normally non-elevated (it is started from the user's shell); the 32-bit `sapi.cpl` lives in `SysWOW64` and is only reached on purpose. Microsoft's docs define the dialog as *per-user* (changes apply to one engine for one user). [EMP, DOC]
7. **Audio format:** `GetOutputFormat` may return any PCM `WAVEFORMATEX` (22050 Hz / 16-bit / mono verified) with `*pOutputFormatId = SPDFID_WaveFormatEx` and a `CoTaskMemAlloc`ed struct. SAPI converts to the device/stream format itself (verified into 8 kHz 8-bit mono, 8 kHz 16-bit mono, 44.1 kHz stereo and 48 kHz stereo WAV files). `Speak` always receives the **engine's own** format in `pWaveFormatEx`, never the target. `GetOutputFormat` is called with `NULL, NULL` arguments (default-format query) and must tolerate that. [EMP, DOC]
8. **`SPEVENT.ullAudioStreamOffset` is in bytes and relative to the start of the current engine `Speak` call** (the engine starts at 0 each call; SAPI adds the running stream position). [EMP]
9. **Word/sentence events: `wParam` = length in characters, `lParam` = character offset into the ORIGINAL text** (markup included, i.e. `ulTextSrcOffset + offset-in-fragment`). The TTS Engine Vendor Porting Guide's event table has the two reversed - it is a documentation error; the `SPEVENTENUM` page, the Microsoft sample and live events agree with each other. [DOC, SRC, EMP]
10. **Never write audio in big blobs.** Measured with 20 ms writes: stop request -> engine silent in 43-128 ms. With one 5-second `Write`: the stop request took **3,518 ms** to take effect, because the engine is blocked inside `Write`. SAPI buffers about 0.5 s (22,050 bytes at 22.05 kHz/16-bit/mono) ahead, after which `Write` blocks and paces the engine to real time. `Write` also blocks while the voice is paused. `GetActions` costs 0.22 microseconds per call: poll between every chunk. [EMP]
11. **SAPI does not apply `SetVolume` to engine audio** (identical SHA-1 of the WAV at volume 100/40/10). The engine must scale samples by `GetVolume()` and by each fragment's `State.Volume`. Rate and pitch are also entirely the engine's job. [EMP]
12. **A crash in the engine kills the host process.** An access violation (exit 0xC0000005) or a C++ exception leaving `Speak` (fail-fast 0xC0000409) both took down the client. Catch everything at every COM boundary; keep fragile code (model inference) in the helper process. [EMP]
13. **One application `Speak` can become several engine `Speak` calls** (SAPI split at `<lang>`/part-of-speech/context changes), and SAPI calls the engine with an **empty fragment** for `Speak(L"", SPF_PURGEBEFORESPEAK)` (how NVDA and others cancel). The engine must return `S_OK` at once for empty input (measured) and for bookmark-only input (described in NaturalVoiceSAPIAdapter's source, not reproduced here), and must not block connecting to a helper before checking `GetActions`. [EMP, SRC]
14. **Creating an `SpVoice` instantiates the default voice's engine immediately** (IVONA's DLL appeared in the process right after `New-Object SAPI.SpVoice`, before any voice access). If Piper TTS is the user's default voice, `CoCreateInstance` + `SetObjectToken` + `GetOutputFormat` run inside every SAPI program's start-up: they must be cheap and must not start the helper process or load a model. [EMP]
15. **Language attribute:** `Language` is a `;`-separated list of hex LCIDs without `0x`; a query `Language=9` matched tokens `409;9` and `411;9`, `Language=409` only the first, `Language=809` only `809`. `809;409` is valid and matches both. A token without `Language` still enumerates but is invisible to any language filter. [EMP, DOC]
16. **Rate:** SAPI defines `-10..10` and says the step size is engine-dependent; the de-facto mapping used by RHVoice, Outloud and NaturalVoiceSAPIAdapter is `speed = 3^(n/10)` (`-10` = 1/3x, `+10` = 3x), so the design spec's `3^(rate/10)` is the community convention. `GetRate()` is a *baseline* to be combined with the fragment's `RateAdj`. [DOC, SRC]
17. **NVDA:** NVDA **2026.1+** is a 64-bit program with a 64-bit SAPI 5 driver (loads the 64-bit engine in-process) *and* a separate 32-bit driver `sapi5_32` (loads the 32-bit engine through a helper); NVDA <= 2025.x is 32-bit. Hence "NVDA loads the 32-bit engine" is true only for old NVDA or when the 32-bit driver is chosen. Both DLLs are still needed. NVDA sends SAPI-XML (`<pitch absmiddle>`, `<volume level>`, `<rate absspeed>`, `<spell>`, `<silence msec>`, `<Bookmark Mark>`, `<pron sym>`, `<lang langid>`), uses its own `ISpAudio` output object (which SAPI configures with the engine's format), listens to Start/EndInputStream and Bookmark events, and cancels with `Speak(NULL, Async|PurgeBeforeSpeak)`. [2nd, SRC]
18. **Installers:** register the x64 DLL with the 64-bit `regsvr32` and the x86 DLL with `SysWOW64\regsvr32`; Inno Setup's `regserver` flag does this per entry with `32bit`/`64bit` (and `Root: HKLM64`/`HKLM32` for token keys). Write each token under the same key name in **both** views. HKCU is shared by 32-bit and 64-bit processes (only `HKCU\Software\Classes` is redirected). [DOC, SRC, EMP]
19. **Windows 11 caveat:** unsigned installers/DLLs get SmartScreen warnings, and Smart App Control (when on) blocks unsigned executables without reputation. [DOC]

### 0.1 Answers to the design spec's open questions (spec section 6)

| Spec item | Answer from this research |
|---|---|
| 6.1 `Language = "809;409"` | **Closed: valid and works.** Semicolon-separated hex LCIDs; a query for either value matches (measured with `EnumerateTokens("Language=...")`, section 4.3). Microsoft's own white paper uses `409;809` and `409;9` as examples. |
| 6.2 Rate semantics | **Closed: keep `3^(n/10)`.** Microsoft documents only the range (-10..10; out-of-range values may be truncated by the engine; granularity engine-dependent) and that `GetRate()` is a baseline to be combined with the XML rate. The `3^(n/10)` curve is what RHVoice (`rate_table`), Outloud and NaturalVoiceSAPIAdapter implement. SAPI XML `absspeed` arrives as given in `State.RateAdj` (measured); relative `speed` values add up across nested tags per the XML tutorial (that the engine receives the sum was not tested). |
| 6.4 Narrator / OneCore | **Closed: out of scope.** Narrator already uses the classic SAPI 5 category; `Speech_OneCore` is for Microsoft-signed voices only (section 4.8). No evidence that a `Speech_OneCore` token would load a third-party engine in Narrator, and none that it is needed. |

### 0.2 Findings that change or sharpen the design spec (`docs/superpowers/specs/2026-10-25-piper-sapi5-voice-design.md`)

| Spec says | Research 01 finding | Action |
|---|---|---|
| 3.4 "start host if needed; wait <= 20 s for HELLO_OK" at the top of `Speak` | SAPI calls `Speak` with an **empty fragment** for every cancel (`Speak(L"", PURGE)`), and bookmark-only requests exist. | Return `S_OK` immediately for no-text input; poll `GetActions` during any wait for the host; never block 20 s without checking `SPVES_ABORT`. |
| 3.1 "SetObjectToken stores the token and reads values" | Correct and cheap. But the engine DLL is loaded and `SetObjectToken`/`GetOutputFormat` called as soon as an `SpVoice` is created while Piper TTS is the default voice. | Keep both trivially cheap; connect to the host lazily in `Speak` only. |
| 3.4 events "byte offset of the engine's output stream" | Offsets are relative to the start of **this engine `Speak` call**; SAPI rebases. One app `Speak` may be several engine `Speak` calls. | Start the byte counter at 0 in every `Speak`; keep no state between calls except the connection. |
| 3.4 "scale samples by volume/100" | Right, and SAPI will not do it. Also multiply by each fragment's `State.Volume/100` (default 100; `<volume level>` arrives per fragment). | Volume = `GetVolume()/100 * State.Volume/100`. |
| 3.1 `ISpTokenUI::DisplayUI` launches the settings exe | Matches IVONA's pattern. The class instance is **new per call and has no token**; `pToken` carries the voice token; `hwndParent` was NULL in the probe's own calls and the docs allow `pszTitle` = NULL, so do not assume either; the call must block and pump messages. | Read `InstallDir` etc. from `pToken`, not from engine member state. Keep the class constructor trivial. |
| 3.3 item 6: default-voice check box writes `DefaultTokenId` "both 64- and 32-bit views" | `HKCU\Software\Microsoft\Speech\Voices` is **not** WOW64-redirected: one write serves both bitnesses (measured: a key written from 64-bit PowerShell was enumerated by 32-bit PowerShell). The *value* is an HKLM path interpreted in each caller's view. | Write `DefaultTokenId` once; make sure the token key name is identical in both HKLM views. |
| 3.5 token under `HKLM\...\Tokens\PiperTTS` and `WOW6432Node` | Confirmed as the only workable place; HKCU tokens are neither enumerated nor instantiable. | No change; state this reason in the spec. |
| "Not signed" (3.6) | Windows 11 Smart App Control blocks unsigned executables that lack reputation, and SmartScreen warns on every new unsigned version. | Document for the user; consider signing later. |
| 3.1 `GetOutputFormat` always 22050/16/mono | Confirmed; NVDA (WASAPI mode) lets SAPI set its `ISpAudio` to exactly the engine's reported format, so no conversion occurs there. | No change. |
| Thread-safety is not discussed for the engine object | `GetOutputFormat`/`GetObjectToken` run on the client thread **concurrently with `Speak`** on SAPI's worker thread. | Make shared members atomic/locked; `GetOutputFormat` must touch no mutable state. |
| Error isolation | A C++ exception or access violation escaping any COM method kills the host program. | `try { ... } catch (...)` in every exported method (`E_FAIL`/`E_OUTOFMEMORY`), no exceptions across DLL boundaries, no work in `DllMain`. |

---

## 1. Interfaces the engine must implement

### 1.1 Interface and header map

| Interface | IID | Header | Implemented by |
|---|---|---|---|
| `ISpTTSEngine` | `A74D7C8E-4CC5-4F2F-A6EB-804DEE18500E` | `sapiddk.h` | the engine |
| `ISpObjectWithToken` | `5B559F40-E952-11D2-BB91-00C04F8EE6C0` | `sapi.h` | the engine |
| `ISpTokenUI` | `F8E690F0-39CB-4843-B8D7-C84696E1119D` | `sapiddk.h` | the engine class or a separate UI class (section 5) |
| `ISpTTSEngineSite` | `9880499B-CCE9-11D2-B503-00C04F797396` | `sapiddk.h` | **SAPI** (the `SpVoice` object) - the engine only calls it |
| `ISpEventSink` (base of the site) | `BE7A9CC9-5F9E-11D2-960F-00C04F8EE628` | `sapi.h` | SAPI |
| `ISpObjectToken` | `14056589-E16C-11D2-BB90-00C04F8EE6C0` | `sapi.h` | SAPI |

Include order for a raw-COM engine: `<windows.h>`, `<sapi.h>`, `<sapiddk.h>`, `<sperror.h>`; link `sapi.lib` (provides `SPDFID_WaveFormatEx` and the IIDs; `__uuidof(ISpTTSEngine)` also works). `sphelper.h`/`spddkhlp.h` pull in ATL and are optional. [HDR, EMP]

`QueryInterface` calls SAPI actually makes on a freshly created engine object [EMP]: `IUnknown`, `ISpObjectWithToken`, `ISpTTSEngine`, and **one undocumented IID `{2D0FA0DB-AEA2-4AE2-9F8A-7AFC7794E56B}`** (queried 2-4 times per instance, absent from every SDK header and from the web). Return `E_NOINTERFACE`; nothing breaks.

### 1.2 `ISpObjectWithToken` (exact, from `sapi.h`)

```cpp
MIDL_INTERFACE("5B559F40-E952-11D2-BB91-00C04F8EE6C0")
ISpObjectWithToken : public IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE SetObjectToken(ISpObjectToken *pToken) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetObjectToken(ISpObjectToken **ppToken) = 0;
};
```

- `SetObjectToken` is called **once**, immediately after the object is created, **on the client thread inside the application's `SetVoice`** (or when `SpVoice` is created with this as the default voice). Keep it fast; read configuration from the token and defer everything else. The token is a full `ISpObjectToken`: `pToken->GetStringValue(L"Name", &psz)` (free with `CoTaskMemFree`), `pToken->OpenKey(L"Attributes", &pKey)`, `GetId`, `GetStorageFileName`. Measured: reading a custom value (`ProbeData`) and `Attributes\Name` inside `SetObjectToken` works. The Microsoft sample does `SpGenericSetObjectToken(pToken, m_cpToken)` (from `spddkhlp.h`: AddRef-and-store). [EMP, SRC]
- `GetObjectToken`: AddRef and return the stored token (`S_OK`). SAPI calls it often - twice per application `Speak`, once on the client thread and once on the worker thread. espeak-ng returns `S_FALSE` with NULL when no token is set; RHVoice `E_UNEXPECTED`. [EMP, SRC]
- The DDK helpers `SpGenericSetObjectToken` / `SpGenericGetObjectToken` exist in `spddkhlp.h`; they are trivial to re-implement without ATL.

### 1.3 `ISpTTSEngine` (exact, from `sapiddk.h`)

```cpp
MIDL_INTERFACE("A74D7C8E-4CC5-4F2F-A6EB-804DEE18500E")
ISpTTSEngine : public IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE Speak(
        DWORD dwSpeakFlags,
        REFGUID rguidFormatId,
        const WAVEFORMATEX *pWaveFormatEx,
        const SPVTEXTFRAG *pTextFragList,
        ISpTTSEngineSite *pOutputSite) = 0;

    virtual HRESULT STDMETHODCALLTYPE GetOutputFormat(
        const GUID *pTargetFmtId,
        const WAVEFORMATEX *pTargetWaveFormatEx,
        GUID *pOutputFormatId,
        WAVEFORMATEX **ppCoMemOutputWaveFormatEx) = 0;
};
```

**`GetOutputFormat`** [DOC ms719572, EMP]

| Parameter | Meaning |
|---|---|
| `pTargetFmtId` | `SPDFID_WaveFormatEx` normally. **May be NULL** (default-format query) - measured: the very first call for a default-device voice is `(NULL, NULL)`. `SPDFID_Text` is allowed by the docs (for debugging; engines need not support it) but never appeared in any test. |
| `pTargetWaveFormatEx` | The wanted format; NULL when `pTargetFmtId` is NULL or Text. |
| `pOutputFormatId` | Write `SPDFID_WaveFormatEx` (`{C31ADBAE-527F-4FF5-A230-F62BB61FF70C}`). |
| `ppCoMemOutputWaveFormatEx` | `CoTaskMemAlloc(sizeof(WAVEFORMATEX))`, filled `wFormatTag=WAVE_FORMAT_PCM(1), nChannels=1, nSamplesPerSec=22050, nAvgBytesPerSec=44100, nBlockAlign=2, wBitsPerSample=16, cbSize=0`. SAPI frees it. |

- It is legal to **ignore the target** and always answer the engine's native format: every reference implementation does (Microsoft sample 11 kHz, RHVoice 16/24 kHz, NaturalVoiceSAPIAdapter 24 kHz, espeak-ng 22.05 kHz, Outloud 8 or 11.025 kHz). The target only matters if the engine can render several rates. [SRC]
- `SpConvertStreamFormatEnum(SPSF_22kHz16BitMono, pOutputFormatId, ppCoMem)` in `sphelper.h` produces exactly the struct above (verified by reading its body: WAVE_FORMAT_PCM, mono, 22050, 16-bit, `nBlockAlign=2`, `nAvgBytesPerSec=44100`, `cbSize=0`, `SPDFID_WaveFormatEx`). [HDR]
- Measured call pattern [EMP]: `SetVoice` -> `GetOutputFormat(NULL,NULL)` -> `GetOutputFormat(WaveFormatEx, <engine's own answer>)` for the default device; for a file-stream output `GetOutputFormat(WaveFormatEx, <stream format>)`; and **once more before every application `Speak`**, on the client thread. Therefore: constant, allocation-only, no locks shared with `Speak`.

**`Speak`** [DOC ms719574 + Porting Guide, EMP]

| Parameter | Meaning |
|---|---|
| `dwSpeakFlags` | Only `0` or `SPF_NLP_SPEAK_PUNC` (`0x40`: speak punctuation aloud, e.g. a full stop is read as the word "period"). SAPI masks off every other flag (`SPF_NLP_MASK`). Measured: application flags `0, 8, 16, 40, 64, 234, 264` reached the engine as `0x0` or `0x40` only. **`SPF_PERSIST_XML`, `SPF_IS_XML`, `SPF_ASYNC`, `SPF_PURGEBEFORESPEAK` never reach the engine.** |
| `rguidFormatId` | `SPDFID_WaveFormatEx` (always, in practice). Guaranteed to be a format the engine returned from an earlier `GetOutputFormat`. |
| `pWaveFormatEx` | **The engine's own previously reported format** (measured: 22050/16/mono even when the target was 8 kHz, 44.1 kHz stereo or 48 kHz stereo). NULL only for `SPDFID_Text`. |
| `pTextFragList` | Singly linked list of `SPVTEXTFRAG`, **read-only and valid only for the duration of the call**. Text is **not NUL-terminated** (`pTextStart` + `ulTextLen` WCHARs). Never modify it (the Microsoft sample casts away `const` to rewrite apostrophes; do not copy that). |
| `pOutputSite` | The `ISpTTSEngineSite`, valid only during the call; do not keep it afterwards (NaturalVoiceSAPIAdapter nulls its copy in a scope guard). |

Return values: `S_OK` for completed *and* for aborted speech; SAPI passes an error `HRESULT` through to a synchronous application `Speak` and records it in `SPVOICESTATUS.hrLastResult` (measured: `E_FAIL` from the engine -> `Speak` returned `0x80004005`, status `hrLastResult=0x80004005`). [EMP]

### 1.4 What `SPEAKFLAGS` means to the application (so you know what you will *not* see) [HDR, DOC ms717252]

```
SPF_DEFAULT=0, SPF_ASYNC=1<<0, SPF_PURGEBEFORESPEAK=1<<1, SPF_IS_FILENAME=1<<2, SPF_IS_XML=1<<3,
SPF_IS_NOT_XML=1<<4, SPF_PERSIST_XML=1<<5, SPF_NLP_SPEAK_PUNC=1<<6, SPF_PARSE_SAPI=1<<7, SPF_PARSE_SSML=1<<8,
SPF_PARSE_AUTODETECT=0
```

Default parsing rule (docs): the text is parsed as XML only if its first character is a left angle bracket. Measured: text `Hi <bookmark mark="x"/> there.` with flags 0 reaches the engine as ONE plain-text fragment containing the literal tag; with `SPF_IS_NOT_XML` the same. With `SPF_IS_XML` it is split into fragments. SAPI performs all XML/SSML parsing (SAPI XML and W3C SSML 1.0 both); the engine never sees raw SSML, only fragments (a `<voice>` element changes the voice inside SAPI, so the engine never sees it either). Unknown tags are passed on as `SPVA_ParseUnknownTag`. [DOC, EMP, 2nd]

### 1.5 Structures (exact, from the headers)

```cpp
typedef struct SPVTEXTFRAG {
    struct SPVTEXTFRAG *pNext;
    SPVSTATE   State;
    LPCWSTR    pTextStart;       // not NUL-terminated
    ULONG      ulTextLen;        // in WCHARs
    ULONG      ulTextSrcOffset;  // offset of pTextStart's text in the ORIGINAL input string (markup counted)
} SPVTEXTFRAG;

typedef struct SPVSTATE {
    SPVACTIONS eAction;
    WORD       LangID;           // 0 unless <lang> / SSML xml:lang
    WORD       wReserved;
    long       EmphAdj;
    long       RateAdj;          // -10..10
    ULONG      Volume;           // 0..100, 100 = default
    SPVPITCH   PitchAdj;         // { long MiddleAdj; long RangeAdj; }
    ULONG      SilenceMSecs;
    SPPHONEID *pPhoneIds;        // SPPHONEID == WCHAR; 0-terminated array of SAPI phoneme ids
    SPPARTOFSPEECH ePartOfSpeech;
    SPVCONTEXT Context;          // { LPCWSTR pCategory, pBefore, pAfter; }
} SPVSTATE;

enum SPVACTIONS { SPVA_Speak = 0, SPVA_Silence, SPVA_Pronounce, SPVA_Bookmark, SPVA_SpellOut, SPVA_Section, SPVA_ParseUnknownTag };
enum SPVLIMITS  { SPMIN_VOLUME = 0, SPMAX_VOLUME = 100, SPMIN_RATE = -10, SPMAX_RATE = 10 };
```

### 1.6 Per-field semantics, verified against live fragments [DOC Porting Guide, EMP]

| Field | Semantics | Observed |
|---|---|---|
| `eAction = SPVA_Speak` | Render `pTextStart/ulTextLen`. | The common case. Leading/trailing whitespace is kept (`"Hello "`, `" there"`, `"world. "`); one plain string -> one fragment. |
| `SPVA_Silence` | Write `State.SilenceMSecs` ms of silence. | `<silence msec="250"/>` -> `SilenceMSecs=250`, **`ulTextLen=0`, `pTextStart` empty** (text is irrelevant). SSML `<break time="300ms"/>` -> `SilenceMSecs=300`, `ulTextSrcOffset=0`, `ulTextLen=0`. |
| `SPVA_Bookmark` | Queue an `SPEI_TTS_BOOKMARK` event at the current audio position. | **`pTextStart/ulTextLen` is the bookmark NAME** (not NUL-terminated: `"b1"`, `"first mark"`, `"42"`), e.g. `<bookmark mark="b1"/>` -> text `b1`, len 2. NVDA sends `<Bookmark Mark="N" />`. SAPI-XML `ulTextSrcOffset` = start of the tag; SSML `<mark name="m1"/>` = offset of the name. |
| `SPVA_SpellOut` | Spell the text letter by letter, including punctuation. | `<spell>abc</spell>` -> `SpellOut`, text `abc`. |
| `SPVA_Pronounce` | Use `pPhoneIds` as the pronunciation of the enclosed text (or just insert it if there is no text). | `<pron sym="h eh 1 l ow">hello</pron>` -> `Pronounce`, text `hello`, `pPhoneIds` -> SAPI phoneme ids (documented table: `h`=26, `eh`=21, `1` primary stress=8, `l`=31, `ow`=35). An engine with no mapping from SAPI phoneme ids to its own phonemes and no lexicon can only ignore `pPhoneIds` and speak the enclosed text (the design spec does). |
| `SPVA_Section` | Documented as unused. | Never seen. |
| `SPVA_ParseUnknownTag` | A non-SAPI XML tag; engines with private tags may interpret it, others ignore. | Text is the **raw tag**: `<mytag foo="1">` (len 15) and `</mytag> ` (len 9, **includes the trailing whitespace**). |
| `LangID` | 0 unless `<lang langid="..">` or SSML `xml:lang`. | `0x0409` on every fragment of an SSML document with `xml:lang="en-US"`; `0x0407` on a `<lang langid="407">` fragment. |
| `EmphAdj` | Non-zero inside `<emph>`. | `1`. |
| `RateAdj` | Rate adjustment for this fragment, one resolved number in -10..10. `absspeed` sets it outright; per the XML tutorial relative `speed` values add up across nested tags. Combine with `site->GetRate()`. | `<rate absspeed="5">` -> `5` (measured). Nested relative `speed` was not run, so that the engine receives the running sum is UNVERIFIED. |
| `Volume` | 0..100, 100 = default. Combine multiplicatively with `site->GetVolume()`: docs example `SetVolume(50)` + `<volume level="50">` = 25 %. | `<volume level="50">` -> `50`. |
| `PitchAdj.MiddleAdj / RangeAdj` | Pitch middle / range adjustments, -10..10, 0 = default. | `<pitch middle="3">` -> `MiddleAdj=3`. NVDA sends `<pitch absmiddle=...>` around every utterance. |
| `ePartOfSpeech` | `SPPS_Unknown` (0) unless `<partofsp>`. | `0x1000` (`SPPS_Noun`). |
| `Context` | `pCategory/pBefore/pAfter` NULL unless `<context>`. | `pCategory="date_mdy"`, others NULL. |

`ulTextSrcOffset` really does point into the original input *including markup*: in the XML test every `SPEI_WORD_BOUNDARY` `lParam` produced by `ulTextSrcOffset + offset-in-fragment` sliced exactly the right word out of the original XML string on the client side (`there` @27, `world.` @54, `Fast` @80, `Quiet` @118 ...). [EMP]

### 1.7 Two SAPI behaviours that surprise implementers [EMP]

1. **One application `Speak` may reach the engine as several `Speak` calls on the same instance.** The XML test (silence, bookmark, rate, volume, pitch, emph, spell, pron, lang, partofsp, context, unknown tag in one string) produced three engine `Speak` calls: fragments 0-10; then a call holding only the `<lang langid="407">` fragment (`LangID=0x0407`, SAPI also fired `SPEI_VOICE_CHANGE` events); then a call starting at the `<partofsp>` fragment. Each call restarts `ullAudioStreamOffset` at 0 (SAPI rebases to the running stream position). Do not keep per-utterance state in the engine object.
2. **Empty and no-op calls exist.** `Speak(L"", SPF_PURGEBEFORESPEAK)` (NVDA's cancel) arrives as an engine `Speak` with ONE `SPVA_Speak` fragment of `ulTextLen=0` [EMP]. A request with bookmarks and no speakable text is described in NaturalVoiceSAPIAdapter's source (a code comment says some clients send such requests to track positions) [SRC]; the probe did not reproduce it, so treat the shape (bookmark fragments, no text) as expected rather than measured. Both cases must return `S_OK` promptly (events for bookmarks still have to be queued, at offset 0, before returning - NaturalVoiceSAPIAdapter does this on purpose).

### 1.8 Rate, volume and pitch: what the numbers mean

- **Range:** rate `-10..10`, volume `0..100` (`SPMIN_RATE/SPMAX_RATE/SPMIN_VOLUME/SPMAX_VOLUME` in `sapi.h`). [HDR] Pitch `-10..10` in the XML tutorial, which adds that for rate and pitch the engine may truncate out-of-range values while SAPI does not (out-of-range volume values are truncated). [DOC ms717077]
- **Rate step size is not specified by Microsoft** (the docs leave the granularity to the engine; `0` is the default rate of the voice). De-facto conventions: RHVoice `rate_table[21]` = `3^(n/10)` (`0.3333 ... 1.0 ... 3.0`); Outloud `pow(3.0, combined/10.0)` (its comment: exponential, +-10 gives 3x); NaturalVoiceSAPIAdapter documents `-10` = 1/3x, `+10` = 3x and maps prosody `rate = n*20 %` (n>=0) or `n*20/3 %` (n<0); the design spec uses `3^(rate/10)` as well. [SRC, 2nd]
- **Combination rule** (docs): `GetRate()`/`GetVolume()` return a *baseline* (what the application did with `ISpVoice::SetRate/SetVolume`); the XML values in `State` are further adjustments to be combined with it. For rate: `n = clamp(GetRate() + State.RateAdj, -10, 10)`; for volume: `v = (GetVolume()/100) * (State.Volume/100)`. [DOC, SRC]
- **Pitch** has no SAPI-wide scale. RHVoice maps `MiddleAdj` through a 49-entry table spanning 0.5x..2.0x (`2^((i-24)/24)`); NaturalVoiceSAPIAdapter maps `-10..10` to -50 %..+50 %; Piper has no pitch control, so the spec ignores it - acceptable. [SRC]
- **SAPI never applies volume or rate to the audio it receives** - verified for volume (identical WAV files at `SetVolume` 100/40/10 while `GetVolume` returned 100/40/10). [EMP]

---

## 2. `ISpTTSEngineSite`: audio, events, actions

### 2.1 Signatures (exact, from `sapiddk.h` / `sapi.h`)

```cpp
ISpTTSEngineSite : public ISpEventSink            // vtable order after IUnknown:
{
    // ISpEventSink
    virtual HRESULT STDMETHODCALLTYPE AddEvents(const SPEVENT *pEventArray, ULONG ulCount) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetEventInterest(ULONGLONG *pullEventInterest) = 0;
    // ISpTTSEngineSite
    virtual DWORD   STDMETHODCALLTYPE GetActions(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE Write(const void *pBuff, ULONG cb, ULONG *pcbWritten) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRate(long *pRateAdjust) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetVolume(USHORT *pusVolume) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetSkipInfo(SPVSKIPTYPE *peType, long *plNumItems) = 0;
    virtual HRESULT STDMETHODCALLTYPE CompleteSkip(long ulNumSkipped) = 0;
};
enum SPVSKIPTYPE  { SPVST_SENTENCE = 1 << 0 };
enum SPVESACTIONS { SPVES_CONTINUE = 0, SPVES_ABORT = 1<<0, SPVES_SKIP = 1<<1, SPVES_RATE = 1<<2, SPVES_VOLUME = 1<<3 };
```

### 2.2 `GetActions` and the four action bits [DOC ms719563/ms719565/ms719567/ms719569, EMP]

- The docs tell engines to call this method frequently while rendering; it only returns a `DWORD`. Cost measured: **0.22 microseconds per call** (200,000 calls in 43.9 ms). Poll before every `Write` chunk, between fragments and between sentences.
- **`SPVES_ABORT`**: stop rendering and return `S_OK` at once. Measured: after `Speak(L"", SPF_PURGEBEFORESPEAK)`, `GetActions` returned `0x1` and the voice stopped within 43-128 ms when the engine wrote 20 ms chunks. Returning `S_OK` (not an error) after an abort is what the Microsoft sample, RHVoice, Outloud and NaturalVoiceSAPIAdapter all do. `Write` does **not** reliably tell you about an abort (see 2.3) - always re-poll `GetActions` after a `Write`.
- **`SPVES_RATE`** / **`SPVES_VOLUME`**: call `GetRate` / `GetVolume`; the bit clears once read. Measured: app `SetRate(5); SetVolume(40)` -> `GetActions` became `0xC`, `GetRate`=5, `GetVolume`=40, then `0x0`. A fast engine renders ahead of playback (the probe handed over 1.4 s of audio in 866 ms of wall time and returned from `Speak` while ~0.5 s was still buffered), so a rate change made late in an utterance may arrive after the last chunk was synthesized: apply it per chunk/sentence, not per sample.
- **`SPVES_SKIP`**: call `GetSkipInfo(&type, &n)` (type is always `SPVST_SENTENCE`; `n` > 0 forward, < 0 backward, 0 = restart current item), skip as many as you can, then **`CompleteSkip(actuallySkipped)`**; per the docs, an engine that could not skip the requested number of items should end its current `Speak` call at once. Measured: `ISpVoice::Skip(L"SENTENCE", 1)` -> `GetActions=0x2`, `GetSkipInfo -> type=1, n=1`, `CompleteSkip(0)` -> the application's `Skip` call returned `itemsSkipped=0`. Engines that do not implement skipping (RHVoice, Outloud, NaturalVoiceSAPIAdapter) call `CompleteSkip(0)` and stop/ignore. [DOC, SRC, EMP]

### 2.3 `Write` - the contract and what it really does [DOC ms719570, EMP]

- `Write(pBuff, cb, pcbWritten)`: `cb` in **bytes**, whole samples only. The docs list `S_OK, E_INVALIDARG, E_POINTER, SPERR_UNINITIALIZED`; `SP_AUDIO_STOPPED` (`0x00045065`, the code audio streams return from Read or Write once stopped) is a **success** code (severity 0), so `FAILED(hr)` is false for it - compare against it explicitly if you test for it. [HDR]
- **`pcbWritten` may be NULL** (verified: `S_OK`) and **must not be trusted**: when a Stop arrived while the engine was blocked in `Write`, the call returned `S_OK` with `*pcbWritten` untouched (the probe pre-set it to `0xFFFFFFFF` and still saw `0xFFFFFFFF`). RHVoice, Outloud and NaturalVoiceSAPIAdapter all treat `S_OK` as "accepted in full" and re-poll `GetActions`. [EMP, SRC]
- **Buffering / blocking** (default audio device, 22.05 kHz mono 16-bit, 20 ms writes): the first 25 `Write`s (22,050 bytes = 0.5 s) returned in <= 0.07 ms each; from the 26th on, `Write` blocked in bursts of ~50-110 ms, pacing the engine to real time. **The engine finishes (`Speak` returns) up to ~0.5 s before the audio finishes playing**: in the 1-sentence test (26,460 bytes = 0.6 s of audio) `Speak` took 67 ms (engine log: `wall=67.08 ms`), while the application saw `START_INPUT_STREAM` at 165 ms and `END_INPUT_STREAM` at 772 ms on its own clock, i.e. 607 ms of playback; the engine log and the client log have different time origins, so compare durations, not timestamps. With a file-stream output nothing blocks.
- **Pause:** while the voice is paused `Write` blocks (one write blocked 1,955 ms = the pause); on `Resume` it continues. **Stop while paused:** the blocked `Write` returned (after 331 ms, the moment the Stop arrived) with `S_OK` and `*pcbWritten` untouched; `GetActions` then showed `SPVES_ABORT`.
- **The big-blob trap:** one `Write` of 220,500 bytes (5 s) blocked the engine for 4,528 ms and a stop request issued after 1.2 s was **not honoured until 3,518 ms later** (when the `Write` finally returned). With 20 ms chunks the same stop took 43-128 ms. Rule: slices of <= 100 ms (<= 4,410 bytes at 22.05 kHz) and a `GetActions` poll before each.
- Two voices (two `ISpVoice` objects, each with its own engine instance) speaking at once to the **default audio device are serialized by SAPI**: the second voice's engine `Speak` began at 697 ms, ~0.54 s after the first one's began, i.e. when the first voice's 0.5 s of audio had finished playing (the audio-output token attribute `NoSerializeAccess` overrides this). So an engine instance is not normally asked to speak concurrently with another instance on the same device. [EMP, DOC]

### 2.4 Events: `AddEvents`, `GetEventInterest`, `SPEVENT` [HDR, DOC ms717254/ms720434/ms717255, EMP]

```cpp
typedef struct SPEVENT {
    SPEVENTENUM       eEventId : 16;
    SPEVENTLPARAMTYPE elParamType : 16;
    ULONG       ulStreamNum;           // SAPI sets it; the engine leaves it 0
    ULONGLONG   ullAudioStreamOffset;  // BYTES (not samples), on a sample boundary, relative to this Speak call
    WPARAM      wParam;
    LPARAM      lParam;
} SPEVENT;
enum SPEVENTLPARAMTYPE { SPET_LPARAM_IS_UNDEFINED=0, SPET_LPARAM_IS_TOKEN, SPET_LPARAM_IS_OBJECT, SPET_LPARAM_IS_POINTER, SPET_LPARAM_IS_STRING };
// TTS events: SPEI_START_INPUT_STREAM=1, END_INPUT_STREAM=2, VOICE_CHANGE=3, TTS_BOOKMARK=4, WORD_BOUNDARY=5,
//             PHONEME=6, SENTENCE_BOUNDARY=7, VISEME=8, TTS_AUDIO_LEVEL=9, TTS_PRIVATE=15
#define SPFEI_FLAGCHECK ((1ui64 << SPEI_RESERVED1) | (1ui64 << SPEI_RESERVED2))      // bits 30 and 33
#define SPFEI(SPEI_ord) ((1ui64 << SPEI_ord) | SPFEI_FLAGCHECK)
#define SPFEI_ALL_TTS_EVENTS (0x000000000000FFFEui64 | SPFEI_FLAGCHECK)
```

| Event | Who sends it | `wParam` | `lParam` | `elParamType` | Notes |
|---|---|---|---|---|---|
| `SPEI_START_INPUT_STREAM` / `SPEI_END_INPUT_STREAM` | **SAPI** (the docs say SAPI fires these; observed - the engine never sends them) | 0 (`END`: 1 for a purged stream, undocumented) | 0 | UNDEFINED | `END` offset = total bytes written. Do not send them. |
| `SPEI_VOICE_CHANGE`, `SPEI_TTS_AUDIO_LEVEL` | SAPI | | | TOKEN / UNDEFINED | Engine never sends. |
| `SPEI_SENTENCE_BOUNDARY` | engine | **character length** of the sentence (incl. punctuation) | **character offset** in the original text | UNDEFINED | |
| `SPEI_WORD_BOUNDARY` | engine | **character length** of the word | **character offset** in the original text | UNDEFINED | Markup is counted in offsets. |
| `SPEI_TTS_BOOKMARK` | engine | bookmark name converted with `_wtol` (0 if not an integer; `"42"` -> 42, `"first mark"` -> 0) | pointer to the NUL-terminated bookmark string | `SPET_LPARAM_IS_STRING` | **SAPI deep-copies the string inside `AddEvents`**: the probe freed and poisoned its buffer immediately afterwards and the application still received `"first mark"` / `"42"`. |
| `SPEI_VISEME` / `SPEI_PHONEME` | engine (optional) | high word = duration in ms, low word = next viseme/phoneme id | low word = current id, high word = `SPVFEATURE` flags | UNDEFINED | Not tested; NaturalVoiceSAPIAdapter sends visemes. |

- **Correction to Microsoft's own porting guide:** its event table says word/sentence `wParam` = offset and `lParam` = length. The `SPEVENTENUM` page says the opposite (`wParam` carries the character length of the word, `lParam` the character position), as do the Microsoft sample (`Event.lParam = Item.ulItemSrcOffset; Event.wParam = Item.ulItemSrcLen`), RHVoice, Outloud, NaturalVoiceSAPIAdapter, and the events an application really receives (measured: `wParam(len)=5 lParam(pos)=27 -> "there"`). The guide's table is wrong. [DOC, SRC, EMP]
- **Interest mask:** `GetEventInterest` returns what the application subscribed to; test bits with `SPFEI(...)` / `(1ui64 << SPEI_x)`, **not** with the enum value. Measured value for `SetInterest(SPFEI_ALL_TTS_EVENTS, ...)`: `0x000000024000FFFF` (SAPI also set bit 0). RHVoice's `SpeakImpl::get_supported_events` tests `event_interest & SPEI_WORD_BOUNDARY` (the enum value 5, a latent bug: it tests bits 0 and 2, not bit 5); Outloud tests it correctly with `(interest & SPFEI(SPEI_WORD_BOUNDARY)) != 0`, NaturalVoiceSAPIAdapter with the automation flags `SVEWordBoundary` etc. NVDA subscribes to Start/End input stream and Bookmark only. Sending events nobody asked for is harmless; skipping ones somebody asked for is not. [SRC, EMP]
- **Order and timing:** events that belong to a stretch of audio must be queued with `AddEvents` **before** the `Write` that carries that audio (docs). Measured: events fire when *playback* reaches `ullAudioStreamOffset` (word events placed 4,410 bytes apart arrived ~100 ms apart although the engine wrote everything in ~2 ms). Offsets must be monotonically non-decreasing. [DOC, EMP]
- **Offsets are relative to the current engine `Speak` call** (start each call at 0). Measured: a second `Speak` on the same voice, engine offset 0, reached the application as `byteOff=26460` = the first stream's total; `START_INPUT_STREAM`/`END_INPUT_STREAM` carry the running totals. [EMP]
- Events on a **file-stream output** could not be observed with this client (no events/status were delivered for any voice, including IVONA, when the output was an `ISpStream` file) - observation only; real-device output delivers them as described. [EMP]

### 2.5 Format conversion [DOC ms719572/ee125017, EMP]

- Per the Porting Guide, SAPI does all audio format conversion for the engine. With a stream output whose format differs from the engine's, SAPI inserts its format converter (the `ISpVoice::SetOutput` docs tie the converter to `fAllowFormatChanges` = FALSE; for an `ISpStreamFormat` the flag is ignored and the stream's format wins). Measured WAV outputs from a 22.05 kHz/16-bit/mono engine: 8 kHz/8-bit/mono (2,778 bytes), 8 kHz/16-bit/mono, 44.1 kHz/16-bit/stereo (53,222 bytes for 0.3 s), 48 kHz/16-bit/stereo - all correct lengths.
- With the default device and `fAllowFormatChanges=TRUE` (the default) SAPI reconfigures the device/output object to the **engine's** format (the `SetOutput` docs recommend TRUE for the default device when the format does not matter). NVDA's own `ISpAudio` output object receives `SetFormat(engine format)` and keeps it (forcing 16-bit PCM, <= 2 channels). [DOC, SRC NVDA sapi5.py]
- Exotic engine formats (8-bit, A-law, float) were not tested; stay with 16-bit PCM mono at a standard rate. UNVERIFIED for anything else.
- Latency note: `SetObjectToken` and the first `GetOutputFormat` run during the application's `SetVoice` call - slow code there delays every program (SAPI hosts such as NVDA create the engine at start-up).

---

## 3. Threading and COM model

### 3.1 What to register: `ThreadingModel=Both`, nothing else works everywhere [EMP, SRC]

Every working engine registers `Both`: the Microsoft sample (`ttsengobj.rgs`: `val ThreadingModel = s 'Both'`, class derived from `CComObjectRootEx<CComMultiThreadModel>`), IVONA 2 on this machine (`ThreadingModel = both` in both registry views), RHVoice (`class_registrar` writes `ThreadingModel=Both`), NaturalVoiceSAPIAdapter (`TTSEngine.rgs`), espeak-ng (WiX), Outloud. The only outlier is `Lej77/windows-text-to-speech` (Rust) which registers `Apartment`.

Measured with the probe (raw COM engine, no free-threaded marshaler, 64-bit client; the 32-bit build gave identical results for `Both` and `Apartment`):

| Registered `ThreadingModel` | Client thread = STA | Client thread = MTA |
|---|---|---|
| **`Both`** | works (created in the main STA) | works (created in the MTA) |
| `Apartment` | works | **fails** - `Speak` = `0x8000FFFF`, END never arrives |
| `Free` | **fails** | works |
| `Neutral` | **fails** (object lands in the neutral apartment) | **fails** |
| (no value) | works | **fails** |

Why: `ISpTTSEngine` is declared `[local]` (no proxy/stub exists), so any cross-apartment hand-off dies in COM (the failing runs show COM asking the object for `IMarshal`, `IStdMarshalInfo`, `IExternalConnection` and ~25 other IIDs). With `Both` the object is created directly in the creator's apartment and SAPI hands the raw pointer to its worker thread without marshaling. Consequence: **the object is used from at least two threads** (below), and the Rust engine's `Apartment` registration only works because most clients are STA - an MTA client (e.g. a Node/Electron or Python MTA host) would fail.

### 3.2 Which thread calls what (one engine instance, `Both`) [EMP]

| Call | Thread |
|---|---|
| `DllGetClassObject`, `IClassFactory::CreateInstance`, `SetObjectToken`, the first `GetOutputFormat` calls | the **client thread that created the voice** (STA "main" or MTA), inside `ISpVoice::SetVoice`/`CoCreateInstance(CLSID_SpVoice)` |
| `Speak` for an **asynchronous** application call (`SPF_ASYNC`, the normal case) | a **SAPI-owned MTA worker thread**, one per `ISpVoice`, reused for every utterance of that voice |
| `Speak` for a **synchronous** application call | the **caller's own thread**, in its apartment (measured: same thread id and apartment as `SetObjectToken`) |
| `GetOutputFormat` + `GetObjectToken` before every application `Speak` | the client thread - and they **can overlap a `Speak` still running on the worker** (queued second `Speak` while the first was synthesizing: `GetOutputFormat` ran on the client thread 400 ms into the worker's `Speak`) |
| `GetObjectToken` once per engine `Speak` | the worker thread |
| `ISpTokenUI::IsUISupported/DisplayUI` | the thread that called `ISpObjectToken::DisplayUI` (for the control panel: its UI thread), on a **new instance** of the UI class |
| `Release` of the last reference / destructor | whichever thread releases the voice (client thread; process exit) |

Rules that follow: no thread-affine state (HWNDs, STA-bound COM pointers, `thread_local` caches filled in `SetObjectToken` and read in `Speak`); every member read by `Speak` and written by anything else is atomic or locked; `GetOutputFormat` touches no mutable state; the worker thread is already COM-initialized as MTA.

### 3.3 Concurrency and lifetime [EMP, DOC]

- **Never two `Speak` calls at once on one instance.** A second application `Speak` is queued; the engine's second `Speak` began (1,623 ms) the instant the first one returned (1,622 ms). (`SPF_PURGEBEFORESPEAK` aborts the running one via `SPVES_ABORT`.) Microsoft's CE-era SAPI docs describe the same guarantee (an engine object is driven from one thread at a time, with SAPI having validated parameters and synchronised before it calls in) - read it as serialised, not as one fixed thread (section 3.2). [DOC CE 6.0]
- **One engine instance per `ISpVoice`**, created when the voice is selected (or when `SpVoice` is created and this is the default voice - IVONA's DLL appeared in the process immediately after `New-Object SAPI.SpVoice`), reused for every `Speak` of that voice, destroyed when the voice is released or another voice is selected (NVDA recreates its `SpVoice` on a voice change). Two `ISpVoice` objects in one process mean two instances; a program using several voices (or `<voice>` tags) creates several. Process-wide state (helper connection, settings cache, log file) therefore needs its own lock; RHVoice keeps the synthesis engine in a mutex-guarded static `shared_ptr` for this reason.
- **Several processes** each load their own copy of the DLL: any heavy shared resource (the model) belongs in a separate process - the design's host.
- **Two voices on the default device are serialized by SAPI** (section 2.3), so instances rarely overlap in practice; do not rely on it.
- `DllCanUnloadNow` must return `S_FALSE` while any object, worker thread, pipe handle or in-flight callback created by the DLL exists (object counter); never create threads that outlive the last `Release` without keeping the DLL alive. No work, no COM calls, no thread creation in `DllMain` (loader lock); `DisableThreadLibraryCalls` is customary (Outloud, `sapi_main.cpp`).

### 3.4 Failure containment [EMP]

- `E_FAIL` returned from `Speak` -> a synchronous application `Speak` returns `0x80004005` and `SPVOICESTATUS.hrLastResult = 0x80004005`; the process lives.
- **Access violation inside `Speak` -> the whole host process died** (exit code `0xC0000005`; Application Error event naming `sapiprobe.dll`). **A C++ exception thrown out of `Speak` -> process died** (exit `0xC0000409`, fail-fast). The CE-era docs claim SAPI wraps every engine call in a try-catch block to protect applications; that does not hold for these two cases on desktop `sapi.dll`.
- Therefore: a `try { ... } catch (...) { return E_FAIL / E_OUTOFMEMORY / E_UNEXPECTED; }` in **every** COM entry point (RHVoice and NaturalVoiceSAPIAdapter do this religiously), and all crash-prone code (model, phonemizer) lives in the helper process.

---

## 4. Registry: voice tokens, CLSIDs, defaults

### 4.1 Token layout - verified against real registrations on this machine [EMP, DOC]

IVONA 2 Brian OEM (NextUp), the reference for a third-party voice with a Settings button. It exists identically in both registry views except for the DLL/bitness-specific value (`libPath`):

```
HKLM\SOFTWARE\Microsoft\Speech\Voices\Tokens\IVONA OEM NextUp OpenSAPI brian22
    (Default)       REG_SZ  IVONA 2 Brian OEM - British English male voice [22kHz]     <- what SAPI/sapi.cpl list
    809             REG_SZ  IVONA 2 Brian OEM - British English male voice [22kHz]     <- optional per-LANGID name
    CLSID           REG_SZ  {547E5989-875B-4E87-93D0-15D65D0E9770}
    voxPath / langPath / lexPath / dictEditorPath / libPath    REG_SZ   (vendor values the engine reads in SetObjectToken)
HKLM\...\Tokens\IVONA OEM NextUp OpenSAPI brian22\Attributes
    Age       REG_SZ  Adult
    Gender    REG_SZ  Male
    Language  REG_SZ  809
    Name      REG_SZ  IVONA 2 Brian OEM                                                <- what System.Speech shows
    Vendor    REG_SZ  IVONA Software Sp. z o.o.
    Version   REG_SZ  Ivona TTS 1.6.75
HKLM\...\Tokens\IVONA OEM NextUp OpenSAPI brian22\UI\EngineProperties
    CLSID     REG_SZ  {547E5989-875B-4E87-93D0-15D65D0E9770}                           <- the SAME CLSID as the engine

HKLM\SOFTWARE\Classes\CLSID\{547E5989-875B-4E87-93D0-15D65D0E9770}                      (64-bit view)
    (Default) = Ivona TTS (OEM)
  \InprocServer32  (Default) = C:\Program Files (x86)\NextUp-Ivona\ivona-sapi\platforms\x86_64-pc-win64\ivona-sapi.dll ; ThreadingModel = both
HKLM\SOFTWARE\Classes\WOW6432Node\CLSID\{547E5989-...}\InprocServer32                   (32-bit view)
    (Default) = ...\platforms\i686-pc-win32\ivona-sapi.dll ; ThreadingModel = both
```

Microsoft David Desktop (Windows' own, for comparison): `(Default)`, `409`, `CLSID={179F3D56-1B0B-42B2-A962-59B7EF59FE1B}`, `LangDataPath` and `VoicePath` (`REG_EXPAND_SZ`, `%windir%\Speech_OneCore\Engines\TTS\en-US\...`), `Attributes\{Age,Gender,Language=409,Name,SharedPronunciation,SpLexicon,Vendor,Version}`; **no `UI` key** (so its `IsUISupported(EngineProperties)` is FALSE and its Settings button is greyed). `LangDataPath`/`VoicePath` are Microsoft-engine values, not SAPI requirements: the white paper lets a vendor add any keys and values it needs, and SAPI ignores them. [DOC, EMP]

The white paper (Table 8, Voice Registry and Attributes) lists as required: token key, `(Default)` language-independent name, `CLSID`, and under `Attributes`: `Age` (`Child|Teen|Adult|Senior`), `Vendor`, `Language` (hex LCID), `Gender` (`Male|Female`), `VendorPreferred`, `Name`; plus `UI\EngineProperties\CLSID` when the voice has a UI. In practice IVONA and Microsoft omit `VendorPreferred` and add `Version`. **Use `Name`, `Gender`, `Age`, `Language`, `Vendor`, `Version`.** [DOC, EMP]

Display names - three different strings, three consumers [EMP]: SAPI's `GetDescription()` and `sapi.cpl` show the token's `(Default)` value; `System.Speech`'s `VoiceInfo.Name` shows `Attributes\Name`; `System.Speech`'s `VoiceInfo.Id` is the token key name; applications that pick by `Id` (NVDA keeps `voice.Id`, a full HKLM path) need a stable key name. Keep the three consistent ("Piper TTS"), and never change the key name between versions.

### 4.2 Where tokens live, and the 32-bit mirror [DOC, EMP]

- Category `SPCAT_VOICES` = `HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Speech\Voices`; tokens under `...\Tokens\<key>`; token enumerators under `...\TokenEnums\<name>` (4.6). Token id = the full path, e.g. `HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Speech\Voices\Tokens\IVONA OEM NextUp OpenSAPI brian22` (this is what `GetId()` returns and what `HKCU\...\Voices\DefaultTokenId` stores).
- A 32-bit process reads the 32-bit view `HKLM\SOFTWARE\WOW6432Node\Microsoft\Speech\Voices\Tokens` (WOW64 redirection of `HKLM\SOFTWARE`); a 64-bit process the native view. **Each bitness enumerates only its own view.** Both views were populated for all four voices on this machine (IVONA and the Microsoft voices alike), with the same key names.
- The `CLSID` value inside the token is resolved in the **caller's** view too: `HKLM\SOFTWARE\Classes\CLSID` for 64-bit callers, `HKLM\SOFTWARE\Classes\WOW6432Node\CLSID` for 32-bit callers. A token present only in the 64-bit view is invisible to every 32-bit program (and vice versa).
- `DllRegisterServer` run by the matching-bitness `regsvr32` writes `HKLM\SOFTWARE\Classes\CLSID\...` (or `HKCR`) and lands in the right view automatically. Writing the *token* keys needs an explicit per-view write (`reg add /reg:64` and `/reg:32`, Inno `HKLM64`/`HKLM32`), or the DLL's `DllRegisterServer` can do it itself (NaturalVoiceSAPIAdapter's `.rgs` does, for its enumerator key).

### 4.3 The `Language` attribute [DOC, EMP]

Format: **hex LCID/LANGID, no `0x`, no leading zeros, `;`-separated for several** (`409`, `809`, `409;9`, `809;409`). The white paper's examples: `409;809`, and `409;9` (US English plus generic English). Measured with `ISpObjectTokenCategory::EnumerateTokens(req, opt)` on tokens A=`409;9`, B=`809`, C=`411;9`:

| Required attributes | Result |
|---|---|
| `Language=409` | A |
| `Language=9` | A, C |
| `Language=809` | B |
| `Language=411` | C |
| `Language=409;Gender=Female` | A (clauses are ANDed) |
| `Language=9;Age!=Child` | A, C |
| `Language=9` + optional `Vendor=V2` | C, A (optional clauses only sort) |
| `Name=b` | B (comparison is case-insensitive) |
| `Language` (existence) | A, B, C - a token without `Language` is excluded |
| no filter | all four, including the token with no `Language` |

So `809;409` (en-GB + en-US) makes the voice visible to both `Language=809` and `Language=409` pickers. `Language` is listed as required by the docs and by NaturalVoiceSAPIAdapter's wiki; a token without it still enumerates but no language-based selection will ever choose it. The same query syntax is used by `<voice required="...">` in SAPI XML and by `SpFindBestToken`. Comparison operators: `=`, `!=`, bare name = exists. [DOC ms717036 Table 5]

### 4.4 Per-user (HKCU) tokens: NOT usable [EMP, HDR, DOC]

1. **Not enumerated.** After creating `HKCU\SOFTWARE\Microsoft\Speech\Voices\Tokens\ZZ_Probe_HKCU_Voice` (complete token: default value, `409`, `CLSID`, `Attributes`), `SAPI.SpVoice.GetVoices()` still returned 4 voices and `System.Speech.GetInstalledVoices()` the same 4, in both 64-bit and 32-bit PowerShell. Only an explicit category id `HKEY_CURRENT_USER\SOFTWARE\Microsoft\Speech\Voices` lists it (identically from both bitnesses, so `HKCU\Software` is not WOW64-redirected). The white paper agrees: `SPCAT_VOICES` is an HKLM id, and HKCU `Voices` holds only the user's default (`DefaultTokenId`, `DefaultTTSRate`) and per-user entries for the voice.
2. **Not instantiable.** Calling `ISpObjectToken::CreateInstance` on an HKCU token whose CLSID is not whitelisted fails with **`E_ACCESSDENIED` (0x80070005) before COM is even asked for the class**; Microsoft's own David engine CLSID in an HKCU token fails the same way; a token whose CLSID is `{A8C680EB-3D32-11D2-9EE7-00C04F797396}` (SpMMAudioOut) succeeds. The whitelist is `HKLM\SOFTWARE\Microsoft\Speech\UserTokens` (`SPREG_SAFE_USER_TOKENS` in `sapi.h`; contents here: `{A8C680EB-...}`=SpMMAudioOut, `{C9E37C15-DF92-4727-85D6-72E5EEB6995A}`=SpUnCompressedLexicon, `{CF3D2E50-53F2-11D2-960C-00C04F8EE628}`=SpMMAudioIn). No Microsoft page documents the key; the behaviour is measured. A token whose *id* looks like an HKLM location (as token enumerators produce) is not subject to the check, even when its data lives elsewhere - measured by wrapping an HKCU key in an `ISpRegDataKey` and calling `ISpObjectTokenInit::InitFromDataKey(SPCAT_VOICES, L"HKEY_LOCAL_MACHINE\\...\\TokenEnums\\ZZProbe\\ZZ_SapiProbe", key)`: the engine then loaded and spoke. (That is how RHVoice and NaturalVoiceSAPIAdapter produce dynamic tokens.)
3. **Conclusions:** the token needs an elevated, machine-wide write in both registry views; there is no per-user voice install. Per-user *settings* belong in `HKCU\Software\<vendor>\...` or `%APPDATA%` (shared by 32- and 64-bit processes). Do not park engine settings in `HKCU\...\Speech\Voices\Tokens\<name>` (the white paper suggests it; it works as plain storage but those keys appear in the explicit-HKCU category and add nothing).

### 4.5 Token enumerators (`TokenEnums`) - the dynamic alternative [SRC, DOC]

`HKLM\SOFTWARE\Microsoft\Speech\Voices\TokenEnums\<Name>` with one value `CLSID={enumerator class}`; the class implements `IEnumSpObjectTokens` (`Next/Skip/Reset/Clone/Item/GetCount`) and returns `ISpObjectToken`s built with `CLSID_SpObjectToken` + `ISpObjectTokenInit::InitFromDataKey(SPCAT_VOICES, id, ISpDataKey*)` over an in-memory `ISpDataKey` (RHVoice `IEnumSpObjectTokensImpl.cpp`/`voice_token.cpp`: id `HKEY_LOCAL_MACHINE\...\Voices\TokenEnums\RHVoice\<name>`, only `OpenKey("Attributes")` and `EnumKeys` implemented; NaturalVoiceSAPIAdapter `VoiceTokenEnumerator.cpp`, `DataKey.h`; Outloud copies RHVoice's). SAPI merges the enumerator's tokens with the static `Tokens` (white paper 4.2). Use it only if the *set of voices* must change without touching HKLM (e.g. a settings window adding Piper voices as separate SAPI voices). Pitfalls documented in NaturalVoiceSAPIAdapter's source: an error returned from the enumerator makes the whole voice enumeration fail, so no SAPI client can list voices (swallow everything, return `S_OK` with fewer tokens); some programs re-create enumerators very often (cache for seconds); the enumerator DLL is loaded into **every** program that enumerates voices (including `Narrator.exe` and `SystemSettings.exe`). The design spec's single static token `PiperTTS` does not need one.

### 4.6 CLSID registration [SRC, DOC, EMP]

Minimum: `HKLM\SOFTWARE\Classes\CLSID\{clsid}\InprocServer32` with `(Default)` = absolute DLL path and `ThreadingModel=Both`; x86 DLL under `HKLM\SOFTWARE\Classes\WOW6432Node\CLSID\{clsid}\InprocServer32`. `ProgID`, `TypeLib`, class description and `Version` (Microsoft sample, NaturalVoiceSAPIAdapter) are optional. RHVoice's own `class_registrar` writes exactly `HKLM\Software\Classes\CLSID\{clsid}\InProcServer32` (default = path) + `ThreadingModel=Both` from `DllRegisterServer`. NaturalVoiceSAPIAdapter additionally supports `regsvr32 /n /i:user` (per-user COM via `ATL::AtlSetPerUserRegistration`), but a per-user CLSID does not help: the *token* must still be HKLM, and **COM ignores `HKCU\Software\Classes` registrations in an elevated process** (measured: an HKCU-registered probe CLSID gave `REGDB_E_CLASSNOTREG 0x80040154` in an elevated PowerShell and worked in the same client launched un-elevated; Microsoft documents the UAC-disabled variant of the rule). Test harnesses that register per-user must therefore run un-elevated.

### 4.7 User defaults [EMP]

`HKCU\SOFTWARE\Microsoft\Speech\Voices`: `DefaultTokenId` (REG_SZ, full HKLM token path - interpreted in the reader's registry view, so the token key must have the same name in both views) and `DefaultTTSRate` (REG_DWORD, 0). sapi.cpl and `ISpVoice` manage these; an installer running elevated must not write them (an elevated installer's `HKCU` can be another user's hive when a standard user elevates with an admin account) - leave default-voice selection to the user's settings window.

### 4.8 `Speech_OneCore`, Narrator, WinRT [DOC, EMP, 2nd, SRC]

- This Windows 10 build has a parallel tree `HKLM\SOFTWARE\Microsoft\Speech_OneCore\{Voices\Tokens, Recognizers, AudioOutput, ...}` with tokens like `MSTTS_V110_enUS_DavidM` (`CLSID={179F3D56-1B0B-42B2-A962-59B7EF59FE1B}`, the same Microsoft engine class as the desktop David, `LangDataPath`/`VoicePath` under `%windir%\Speech_OneCore\...`, extra attributes `DataVersion`, `SayAsSupport`) and a user default `HKCU\SOFTWARE\Microsoft\Speech_OneCore\Voices\DefaultTokenId`. It backs the Settings app (Time & language > Speech) and `Windows.Media.SpeechSynthesis`.
- **WinRT / Settings: no third-party voices.** The `SpeechSynthesizer` docs restrict it to voices signed by Microsoft. A Piper-on-SAPI author (Lej77) tried and reports the same: the SAPI engine does not appear in the modern Settings app under Time & language > Speech > Voices. A 2023 Microsoft Q&A thread from a Piper/Coqui user adding tokens under `Speech_OneCore\Voices\Tokens` ends with no working method. NaturalVoiceSAPIAdapter's wiki says UWP apps are limited to OneCore voices and cannot use SAPI 5 voices.
- **Narrator: classic SAPI 5 voices work.** Microsoft's Narrator guide says Narrator works with SAPI 5-based speech synthesizers and that, once installed, their voices show up in Narrator's voice list (third-party providers named: Harpo, CereProc, NextUp, Eloquence, Vocalizer Expressive). Lej77's README says the SAPI voice does appear in the modern Settings app under Accessibility > Narrator > Choose a voice. On this machine `Narrator.exe` is **64-bit only** (`System32`, no `SysWOW64` copy), so Narrator uses the 64-bit engine DLL and the 64-bit registry view. NaturalVoiceSAPIAdapter's enumerator contains `IsRunningInWin11Narrator()` (build 22621 or later and the process is `Narrator.exe` or `SystemSettings.exe`; it then skips its local natural voices because Narrator ships its own copy of the Speech SDK under the same DLL names). Its source comment shows that the enumerator DLL does get loaded into those processes, i.e. Narrator on Windows 11 consults SAPI token enumerators. [SRC] Lej77's Piper engine writes its token to both `Speech\Voices\Tokens` and `Speech_OneCore\Voices\Tokens` (a location its README labels as the modern voices path); nothing established which registration makes Narrator list it, and Microsoft's docs only promise the classic one.
- **Other readers of `Speech_OneCore` through SAPI:** Chrome reads it with an `ISpObjectTokenCategory` set to `HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Speech_OneCore\Voices` (Mozilla bug 1544143 notes this is not an official interface; the same bug added OneCore voices to Firefox 106). Whether such a browser would list and instantiate a third-party token placed there is UNVERIFIED.
- **Verdict:** register only in the classic category. A `Speech_OneCore` registration is optional, unproven, and unsupported by Microsoft.

### 4.9 2026-10-26 addendum: pipe identity [EMP, DOC]

The engine reaches the host over a named pipe. A token is per-machine, but the processes that load the engine are
not alike: the same user non-elevated and elevated, SYSTEM (NVDA on the secure desktop and the sign-in screen runs
there, in the user's session), other users in the same session (Run as different user). The 1.0 build before the fix
named the pipe `PiperTTS.SAPI.<session>.<voice>` and created it with a NULL `SECURITY_ATTRIBUTES`. A named pipe's
default DACL gives full control to SYSTEM, Administrators and the creator owner and read access to Everyone and
Anonymous; an elevated token's default owner is `BUILTIN\Administrators`, not the user. **Measured:** a host started by
an elevated `System.Speech` client, then the same speak from `runas /trustlevel:0x20000` (High IL, Administrators
deny-only): `cannot open the voice pipe (error 5)` in `sapi.log` and a 46-byte WAV, silence until the host's idle exit.
Any local process could also create the guessable name first (pipe squatting) and receive the text, or impersonate a
client (the default client QoS is `SecurityImpersonation`).

The model since:
- Name `\\.\pipe\PiperTTS.SAPI.<session>.<user SID>.<slug>`: the string SID of the process token's `TokenUser`; when it
  cannot be read there is no name (the host exits 3, the client fails with "cannot determine the current user"). The
  host is started by the client and inherits its token, so both compute the same name.
  Elevated and non-elevated programs of one user share one host; SYSTEM and other users get their own.
- Explicit DACL `D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;<user SID>)`, passed to every `CreateNamedPipeW` of the host. No
  integrity label is set: an object created by a High-IL process gets no label and counts as Medium, so non-elevated
  programs of the same user may open it.
- The client opens the pipe with `SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION` and, before HELLO, checks the
  server: `GetNamedPipeServerProcessId` -> `OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)` ->
  `QueryFullProcessImageNameW` equals the expected `bin\PiperSapiHost.exe` (case-insensitive after
  `GetFullPathNameW`, or the expected exe's own `GetFinalPathNameByHandleW`). The reported path is never opened (a
  server-chosen `\\server\share` path would make the client log on there), and one that starts with `\\` never
  matches. Anything else ends the connect with "another program answered on the voice pipe (process <id>, <image>)";
  a server end that closed meanwhile (an idle exit) is retried as before.
- `PiperSapiHost.exe --shutdown-all` (Setup, the uninstaller) enumerates `\\.\pipe\` and stops every host of a voice in
  the voices folder, whichever account owns it: the DACL admits Administrators. SHUTDOWN goes only to a server whose
  image is that same exe (the check above), and every step is bounded (busy pipes 3 s in all, SHUTDOWN and DONE 3 s
  per host, the exits 5 s together), so a squatter cannot hold up the elevated Setup or uninstaller.

---

## 5. The "Settings..." button (engine properties UI)

### 5.1 Interface and constants (exact, from `sapiddk.h` / `sapi.h`)

```cpp
MIDL_INTERFACE("F8E690F0-39CB-4843-B8D7-C84696E1119D")
ISpTokenUI : public IUnknown
{
    virtual /*[local]*/ HRESULT STDMETHODCALLTYPE IsUISupported(
        LPCWSTR pszTypeOfUI, void *pvExtraData, ULONG cbExtraData,
        IUnknown *punkObject, BOOL *pfSupported) = 0;

    virtual /*[local]*/ HRESULT STDMETHODCALLTYPE DisplayUI(
        HWND hwndParent, _In_opt_ LPCWSTR pszTitle, LPCWSTR pszTypeOfUI,
        void *pvExtraData, ULONG cbExtraData,
        ISpObjectToken *pToken, IUnknown *punkObject) = 0;
};
#define SPDUI_EngineProperties  L"EngineProperties"     // the one the Speech control panel uses
// also: SPDUI_AddRemoveWord, SPDUI_UserTraining, SPDUI_MicTraining, SPDUI_RecoProfileProperties,
//       SPDUI_AudioProperties, SPDUI_AudioVolume, SPDUI_UserEnrollment, SPDUI_ShareData, SPDUI_Tutorial
#define SPTOKENKEY_UI  L"UI"
```

The MSDN page for `IsUISupported` prints the first parameter as `LPCWSTR *` - a typo; the header is `LPCWSTR`. The Porting Guide's example `IsUISupported` simply returns `S_OK` with `*pfSupported = (wcscmp(pszTypeOfUI, SPDUI_EngineProperties) == 0)` and its `DisplayUI` runs a dialog and returns its `HRESULT`. Return codes in the docs: `S_OK, S_FALSE, E_INVALIDARG, E_POINTER, FAILED(hr)`; `*pfSupported = TRUE` with `S_FALSE` means the UI type exists but cannot be shown with the current parameters or environment. The SAPI 5.4 UI table's remark that `SPDUI_EngineProperties` exists only for SAPI 5.0 engines (not 5.1 or later) contradicts the dedicated page and the evidence below (IVONA's Settings works on Windows 10) - ignore it. [HDR, DOC]

### 5.2 Registry layout that enables the button [EMP, DOC]

```
HKLM\SOFTWARE\Microsoft\Speech\Voices\Tokens\<TokenKey>\UI\EngineProperties
    CLSID   REG_SZ   {clsid of a COM class that implements ISpTokenUI}
```

(and the same under `WOW6432Node`, with that class registered in the matching view). Verified on this machine: `IsUISupported("EngineProperties")` is TRUE for IVONA (key present, `CLSID` = the engine's own CLSID) and FALSE for the three Microsoft voices (no `UI` key), from both 64-bit and 32-bit hosts (each loaded its own bitness of `ivona-sapi.dll`). Microsoft's docs say that when the engine does not support the Engine Properties UI (per `IsUISupported`) the Settings button is unavailable. Older text calls the button Properties. [EMP, DOC]

**The UI class does not need its own CLSID.** IVONA points `UI\EngineProperties\CLSID` at the engine class; the probe did the same and it worked. A separate small class is equally valid (the Microsoft Porting Guide shows a separate `SpTtsEngUI`). Choose by dependency hygiene: the UI class can then be loaded without dragging the engine's statics in.

### 5.3 What SAPI does with it, and what the engine receives [EMP]

Measured with the probe (UI class = engine class), calling through SAPI's own entry points:

| Application call | Engine-side `IsUISupported` | Engine-side `DisplayUI` |
|---|---|---|
| `ISpObjectToken::IsUISupported(EngineProperties, NULL, 0, NULL, &f)` | type `"EngineProperties"`, `pvExtraData=NULL`, `cb=0`, `punkObject=NULL` | |
| `ISpObjectToken::IsUISupported(AddRemoveWord, ...)` | not called - the sub-key `UI\AddRemoveWord` does not exist, SAPI answers FALSE itself | |
| `ISpObjectToken::DisplayUI(NULL, L"Probe Title", EngineProperties, NULL, 0, NULL)` | | `hwnd=NULL`, `pszTitle="Probe Title"`, `pvExtraData=NULL`, `cb=0`, **`pToken` = the voice token** (id `HKEY_LOCAL_MACHINE\...`), `punkObject=NULL` |
| `ISpVoice::IsUISupported(EngineProperties, NULL, 0)` | `punkObject` = **the `SpVoice` object** (non-NULL) | |
| `ISpVoice::DisplayUI(NULL, L"Voice Title", EngineProperties, NULL, 0)` | | `pToken` = the voice's token, `punkObject` = the `SpVoice` |

- **A new instance of the UI class is created for every call** (each `IsUISupported` and each `DisplayUI` shows a fresh CONSTRUCT/DESTRUCT), **`SetObjectToken` is not called on it**, and the call runs on the caller's thread in the caller's apartment. If the UI class *is* the engine class, its constructor must therefore be trivial (no host connection, no model, no registry sweep) and every path must work from `pToken` alone.
- **`DisplayUI` is synchronous**: the probe slept 1.5 s inside it and the caller was blocked for 1,514 ms. Microsoft's docs agree: the call returns only after the UI has been closed.
- SAPI validates the arguments before calling the engine: `ISpObjectToken::DisplayUI` with `hwnd=0x1234` (not a window) and a NULL title returned `E_INVALIDARG` without reaching the engine (which of the two arguments is checked is UNVERIFIED). The docs allow `pszTitle = NULL` (the engine then supplies its own default title).
- What the Speech control panel itself passes (`hwndParent`, `pszTitle`, `punkObject`, `pvExtraData`) is **UNVERIFIED** - see 5.6. Write the UI to cope with every one of them being NULL/zero and with `pToken` possibly NULL (fall back to the class's own default token location).

### 5.4 Which `sapi.cpl`, which process, which bitness [EMP, DOC, 2nd]

- The Control Panel item "Text to Speech" is `Microsoft.TextToSpeech`, CLSID `{D17D1D6D-CC3F-4815-8FE3-607E7D5D10B3}`; its `Shell\Open\Command` is `%SystemRoot%\System32\rundll32.exe %SystemRoot%\System32\shell32.dll,Control_RunDLL %SystemRoot%\System32\Speech\SpeechUX\sapi.cpl` (read from this machine's registry). That is the **64-bit `rundll32.exe` hosting the 64-bit `sapi.cpl`** (PE machine `AMD64`): it lists the voices of the **64-bit registry view** and loads the **64-bit** engine/UI DLL, in a normally **non-elevated** process (started from the user's shell; UNVERIFIED for sapi.cpl itself).
- A **32-bit** `sapi.cpl` exists at `%SystemRoot%\SysWOW64\Speech\SpeechUX\sapi.cpl` (PE `I386`; also 32-bit `rundll32.exe` and `shell32.dll` in `SysWOW64`). It lists the 32-bit view and loads the 32-bit DLL. Genesys documents using exactly that file to configure a 32-bit SAPI consumer, and that the Control Panel's Speech applet does not configure it. A user never reaches it by accident.
- Consequently the **UI class must exist in the 64-bit build for the normal path**, and the 32-bit build only matters for people who deliberately run the 32-bit applet. Both are registered anyway because the engine is.
- The dialog is documented as **per-user, per-engine**: its changes affect neither other engines nor other users. The host process is normally not elevated, so **an HKLM write fails with `ERROR_ACCESS_DENIED`** (derived from the process token, not measured inside sapi.cpl): settings go to HKCU or `%APPDATA%`/`%LOCALAPPDATA%` (shared by the 32- and 64-bit DLLs and by the engine in every client process).
- Other `SPDUI_*` types (`AddRemoveWord`, training, microphone wizards) are recognizer/dictation features; a TTS engine implements only `EngineProperties`. Return `*pfSupported = FALSE` for the rest. [DOC]

### 5.5 Implementation notes (derived, not code)

1. `IsUISupported`: `S_OK`, `*pfSupported = (type && 0 == wcscmp(type, SPDUI_EngineProperties))`; accept NULL `pvExtraData`/`punkObject`; `E_POINTER` only when `pfSupported` is NULL.
2. `DisplayUI`: check the type, take the config location from `pToken` (`GetStringValue`), run the modal UI, return `S_OK` (also after Cancel). The IVONA/sample pattern is to block in a dialog; the design spec launches `PiperVoiceSettings.exe --parent <hwnd>` and waits: use `CreateProcess`, then a `MsgWaitForMultipleObjects(QS_ALLINPUT)` loop that dispatches messages (the caller may be a UI thread - the control panel is), `EnableWindow(hwndParent, FALSE)` while it runs and `TRUE` afterwards (guard `hwndParent == NULL`), and `AllowSetForegroundWindow(childPid)` so the child can take focus. Wrap everything in `try/catch(...)`.
3. Blind users use this dialog: standard Win32 controls with a label before every edit/combo, `WS_TABSTOP` order, no owner-drawn controls (the design spec already says this).
4. Register the UI class (if separate) and the `UI\EngineProperties` key in **both** registry views.

### 5.6 What would settle the remaining unknowns (needs a machine-wide registration - do only with the user's consent)

Register the probe voice in HKLM (both views; `research\sapi-probe\probe_reg.ps1` writes the HKCU equivalent and shows every key), open Control Panel > Text to Speech, select it, and read `logs\*.log`: the Settings button state, the exact `DisplayUI` arguments from `sapi.cpl`, and the `Speak` flags/text of "Preview Voice". This research deliberately did not modify HKLM.

---

## 6. Reference implementations

All clones are shallow (`--depth 1`) unless noted and are third-party sources (add `research/refs/` and `research/sapi-probe/out`, `research/sapi-probe/logs` to `.gitignore`; no `.gitignore` was created by this research). Key files are listed with absolute paths; line numbers are from the cloned commits.

| Repo | URL / commit | Licence | Local path |
|---|---|---|---|
| **Microsoft SAPI sample TTS engine + TtsApplication** (Speech SDK lineage) | https://github.com/microsoft/Windows-classic-samples, commit `434f600` (2026-09-02), sparse-checked `Samples/Win7Samples/winui/speech/{engines,ttsapplication}` | MIT (repo `LICENSE`) | `research\refs\Windows-classic-samples` |
| **espeak-ng** (in-tree SAPI skeleton) | https://github.com/espeak-ng/espeak-ng, commit `ba90c8e` (2026-09-22) | GPL-3.0-or-later | `research\refs\espeak-ng` |
| **RHVoice** | https://github.com/RHVoice/RHVoice, commit `1f0c575` (2026-10-22) | `src/sapi/*`: LGPL-2.1-or-later per file headers (`LICENSE.md` is GPLv2 text; the packaging scripts GPLv3) | `research\refs\RHVoice` |
| **NaturalVoiceSAPIAdapter** (+ its wiki) | https://github.com/gexgd0419/NaturalVoiceSAPIAdapter, commit `26194d5` (v0.2.10, 2026-10-14); wiki https://github.com/gexgd0419/NaturalVoiceSAPIAdapter.wiki.git | MIT | `...\research\refs\NaturalVoiceSAPIAdapter` and `...\refs\NaturalVoiceSAPIAdapter.wiki` |
| *extra:* **outloud-sapi5** | https://github.com/joshknnd1982/outloud-sapi5, commit `df9f565` (2026-10-01) | MIT (engine files are IBM's) | `...\research\refs\outloud-sapi5` |
| *extra:* **windows-text-to-speech** (Rust SAPI engine + Piper) | https://github.com/Lej77/windows-text-to-speech, commit `d7bdad9` (2025-11-24) | MIT or Apache-2.0 | `...\research\refs\windows-text-to-speech` |
| *extra:* **TTSApplicationSample** (test app) | https://github.com/gexgd0419/TTSApplicationSample | MIT | `...\research\refs\TTSApplicationSample` |

**A note on "Speech SDK 5.1 sample".** The SDK 5.1 sample engine (`TtsEng`, `ttseng.dll`, `MkVoice`) is only in the Microsoft download `SpeechSDK51.exe` (https://www.microsoft.com/en-us/download/details.aspx?id=10121); no GitHub mirror of that tree was found. Its direct descendant is the Win7 SDK sample in `microsoft/Windows-classic-samples` (class `CTTSEngObj`, files `ttsengobj.cpp/.h/.rgs`, `SampleTtsEngine.*`, `MakeVoice`; the same sample as the 2009 Windows SDK 7.0, byte-identical in the `pauldotknopf/WindowsSDK7-Samples` mirror, which was therefore not kept). There is no `ttseng.rgs`; the registration script is `ttsengobj.rgs`. The Porting Guide's `SpTtsEngUI` (Settings dialog) example has no counterpart in the sample.

### 6.1 Microsoft sample (`...\Windows-classic-samples\Samples\Win7Samples\winui\speech\engines\samplettsengine\`)

Files: `samplettsengine\ttsengobj.cpp` (747 lines), `ttsengobj.h`, `ttsengobj.rgs`, `SampleTtsEngine.cpp` (DLL exports through ATL `CComModule`), `SampleTtsEngine.def`, `SampleTtsEngine.idl`, `SampleTtsEngine.vcproj`; `makevoice\MakeVoice.cpp`; `Readme.txt`; test app in `..\ttsapplication\`.
- *Output format:* `GetOutputFormat` ignores the target and returns `SpConvertStreamFormatEnum(SPSF_11kHz16BitMono, ...)` (L459-468); `Speak` ignores `pWaveFormatEx`.
- *`GetActions` polling:* loop condition `!(pOutputSite->GetActions() & SPVES_ABORT)` per sentence and per item (L261, L335); silence is written in 1,000-byte chunks with the same check (L384-409); `SPVES_SKIP` -> `GetSkipInfo` + `CompleteSkip(0)` (L264-275); rate/volume are not handled at all.
- *Events:* `SPEI_SENTENCE_BOUNDARY` and `SPEI_WORD_BOUNDARY` with `lParam = source offset`, `wParam = source length`, `elParamType = SPET_LPARAM_IS_UNDEFINED`, offset = running byte counter `m_ullAudioOff` queued **before** the `Write` (L292-310, L363-378); bookmarks as `SPET_LPARAM_IS_STRING` with a temporary `_malloca` copy freed right after `AddEvents` and `wParam = _wtol(name)` (L412-430) - which is how we know SAPI copies the string.
- *Token registration:* not in the DLL. `MakeVoice.cpp` L149-191 calls `SpCreateNewTokenEx(SPCAT_VOICES, key, &CLSID_SampleTTSEngine, L"Sample TTS Voice", 0x409, L"Sample TTS Voice", ...)` then sets `Attributes\{Gender,Name,Language,Age,Vendor}` and a custom `VoiceData` value on the token; `SetObjectToken` memory-maps the file named by `VoiceData`. The DLL's `DllRegisterServer` registers the class only (`ThreadingModel=Both`, `ttsengobj.rgs`).
- *32/64-bit & installer:* `.vcproj` has Win32 and x64 configurations (`x64\Release`), registration by post-build `regsvr32 /s /c`; no installer. Class derives `CComObjectRootEx<CComMultiThreadModel>`.

### 6.2 espeak-ng (`...\refs\espeak-ng\src\windows\`)

`com\ttsengine.cpp` (282 lines, hand-written COM, no ATL), `com\comentrypoints.c` (83 lines: class factory in plain C, `DllGetClassObject`, `DllCanUnloadNow` - the shortest correct COM server in the set), `installer\Product.wxs` (WiX), `docs\building.md` L39.
- *Output format:* fixed 22,050 Hz / 16-bit / mono PCM (L215-233) - the same format the design spec picks.
- *`GetActions`:* once per fragment and again in the synth callback (abort -> `return 1`); no skip/rate/volume handling; no events emitted.
- *Registration:* the DLL has no `DllRegisterServer`. `Product.wxs` registers only `HKLM\Software\Classes\CLSID\{61D23633-...}\InprocServer32` (`ThreadingModel=Both`); the `SapiEnglish` feature that would add voices is commented out, **`Speak` ends with `return E_NOTIMPL`**, and `docs/building.md` states that this release ships no SAPI 5 voices. It is an unfinished skeleton, not a model of correctness.
- *32/64-bit:* WiX `Win64` variable -> one MSI per platform. The README points to a third-party SAPI 5 engine for eSpeak NG, `gozaltech/espeak-ng-sapi`.

### 6.3 RHVoice (`...\refs\RHVoice\src\sapi\`, packaging in `src\wininst\SConscript` + `site_scons\RHVoicePackaging\windows.py`)

- *Output format:* `ISpTTSEngineImpl::GetOutputFormat` ignores the target; 24,000 Hz (16,000 Hz at minimum quality) / 16-bit / mono (ISpTTSEngineImpl.cpp L69-89).
- *`GetActions`:* `SpeakImpl::check_actions()` (L93-108) is called before every `Write`, word/sentence/bookmark event: abort -> stop; skip -> `CompleteSkip(0)` and stop; `SPVES_RATE`/`SPVES_VOLUME` -> re-read `GetRate()`/`GetVolume()`. `play_speech` (L110-130) loops until all bytes are accepted and trusts `S_OK`. Rate via a 21-entry `3^(n/10)` table, pitch via a 49-entry `2^(n/24)` table, volume = `min(v,100)/100`.
- *Events:* word/sentence boundaries (`wParam = length`, `lParam = position` = `ulTextSrcOffset + offset`), bookmarks (`SPET_LPARAM_IS_STRING`, `wParam` from a locale-independent integer parse), `ullAudioStreamOffset = bytes_written`. Silence fragments become `add_break`; Pronounce/ParseUnknownTag are ignored. (Interest-mask test bug noted in 2.4.)
- *Token registration:* **dynamic**: `HKLM\Software\Microsoft\Speech\Voices\TokenEnums\RHVoice` with `CLSID={d7577808-7ade-4dea-a5b7-ee314d6ef3a1}`; `IEnumSpObjectTokensImpl` builds tokens from the loaded voice profiles; each token exposes `CLSID` and `Attributes\{Age=Adult,Vendor,Language=<hex>,Gender,Name}` through a hand-written `ISpDataKey` (`voice_token.cpp`). The engine finds its voice by `Attributes\Name` in `SetObjectToken`.
- *Process-wide engine:* `tts_base::get_engine()` keeps one shared `engine` under a mutex; per-user config is copied on first use from `%ProgramData%\rhvoice.org\RHVoice\config\RHVoice.ini` to `%APPDATA%\RHVoice\RHVoice.ini`.
- *32/64-bit & installer:* separate `RHVoiceSvr.dll` per architecture, one WiX MSI per architecture (`core_packager`: `ProgramFilesFolder` vs `ProgramFiles64Folder`, COM classes declared with `ThreadingModel="both"`, the token-enumerator `CLSID` value written as a `RegistryValue` under `Root="HKLM"` - the 64-bit package writes the native view, the 32-bit package the WOW6432Node view), carried by an NSIS bootstrapper (`nsis_bootstrapper_packager`) that holds the 32-bit MSI and, when enabled, the 64-bit one. No Settings button (configuration is an INI file / separate tool).

### 6.4 NaturalVoiceSAPIAdapter (`...\refs\NaturalVoiceSAPIAdapter\`)

- *Output format:* `GetOutputFormat` ignores the target and returns `SpConvertStreamFormatEnum(SPSF_24kHz16BitMono, ...)` (`TTSEngine.cpp` L220-225); the wiki says SAPI converts for clients that want another format.
- *`GetActions`:* `Speak` (L68-218) runs synthesis on a worker future and polls `GetActions()` every 10 ms; `SPVES_ABORT` -> start cancelling and return `S_OK` immediately (the cancel is awaited at the start of the next `Speak`); `SPVES_SKIP` -> `CompleteSkip(0)`; rate/volume are read once at the start (`GetVolume`/`GetRate`) and merged with each fragment's `Volume`/`RateAdj`/`PitchAdj` into SSML `<prosody>` (L869-898). Trailing-silence trimming and "bookmark-only Speak" handling are worth reading (L460-535, L1144-1158).
- *Events:* word/sentence/viseme/bookmark mapped from the online service's offsets, `lParam = offset`, `wParam = length` after `MapTextOffset` re-maps SSML offsets to original SAPI text offsets (L1160-1222) - the best example of correct `ulTextSrcOffset` handling; a per-`Speak` mutex-guarded `m_pOutputSite`.
- *Token registration:* **dynamic enumerator** `HKLM\SOFTWARE\Microsoft\Speech\Voices\TokenEnums\NaturalVoiceEnumerator\CLSID` (`VoiceTokenEnumerator.rgs`), tokens built in memory with `CLSID_SpObjectTokenEnum` + `DataKey.h`; per-token `NaturalVoiceConfig` subkey; `Language` values like `409;9` (`LanguageIDsFromLocaleName`); config for the enumerator and engine lives in `HKCU\Software\NaturalVoiceSAPIAdapter`.
- *32/64-bit & installer:* `x86\`, `x64\`, `arm64\` DLLs; `Installer.exe` (`Install.cpp`) runs the matching `regsvr32 /s <dll>` elevated via `ShellExecuteEx(runas)` per bitness and writes an Apps-and-Features key; `DllInstall` supports per-user COM registration; an `Arm64XForwarder` DLL is registered for ARM64. Uninstall runs `regsvr32 /u`. Files must not be moved after installation (the registry stores absolute paths).
- *Threading/registration:* `ThreadingModel=Both` in both `.rgs` files; exceptions never cross the COM boundary (`try/catch(...)` at every entry).

### 6.5 Other open-source SAPI 5 engines found (only those actually seen)

- **`joshknnd1982/outloud-sapi5`** (MIT, 2026-10): the closest architecture to the design - thin 32-bit and 64-bit SAPI DLLs talking over a named pipe (`\\.\pipe\OutloudTTS`) to a 32-bit host process (`outloud_host.exe`, because the IBM engine is 32-bit only), a token-enumerator registration like RHVoice's, Inno Setup script `installer\outloud.iss` (`regserver` with `32bit`/`64bit` flags, `ArchitecturesInstallIn64BitMode=x64compatible`, `PrivilegesRequired=admin`, pre-install `--shutdown` of the running host), per-user settings in `%APPDATA%\OutloudSAPI\settings.ini`, a separate config exe instead of a Settings button. `src\ISpTTSEngineImpl.cpp` has the cleanest `Speak`: fragment walk, `SPFEI` interest test, rate `pow(3, n/10)`, volume product, bookmark/word/sentence markers, `GetActions` + `Write` + `AddEvents` in `on_audio`/`on_index`, and a comment warning that `pcbWritten` cannot be trusted across SAPI hosts. Same author: `lucent-tts-sapi5`, `echogppc-sapi5`. Licence trap (its `NOTICE.md`): `com.*`, `registry.*`, `utils.hpp`, `sapi_main.cpp`, `ISpDataKeyImpl.*`, `IEnumSpObjectTokensImpl.*`, `ISpTTSEngineImpl.hpp` and `voice_token.*` are adapted from Gozaltech's BstSpeech-sapi and are **not** under the repo's MIT licence; `ISpTTSEngineImpl.cpp`, `engine_client.cpp`, `outloud_host.cpp` and `outloud.iss` are the MIT part. Read, do not paste.
- **`Lej77/windows-text-to-speech`** (MIT/Apache-2.0, last commit 2025-11): Rust SAPI engine with Piper models via `piper-rs`; registers `ThreadingModel=Apartment` (fails in MTA clients, section 3.1) and writes its token to both `Speech\Voices\Tokens` and `Speech_OneCore\Voices\Tokens`; needs the VC++ runtime (not statically linked); README: voices appear in the Speech control panel and Narrator's "Choose a voice", not in Settings > Speech; `regsvr32` needs admin; files must not move.
- **`gexgd0419/TTSApplicationSample`** (MIT): the Microsoft `TtsApplication` sample with UTF-8 files, multi-line text, detailed phoneme/viseme event display - the quickest way to see events from an engine. Needs building.
- Not cloned, seen on GitHub: `gozaltech/espeak-ng-sapi` (GPL-3.0, x86+x64, CMake, installer + configurator); `datajake1999/SAPI5IBMTTS` (IBM TTS wrapper derived from the Microsoft sample: `ttseng.cpp/.def/.idl`, `ttsengobj.cpp/.h`); `AssisitveAI/SAPI_SuperTonic3` (MIT; a .NET 8 `TtsEngineSsml` engine + ONNX Runtime exposed through .NET COM hosting + Inno Setup - managed, so not a model for a native 32-bit DLL); `Mahmood-Taghavi/eSpeakPlus` (GPL-3.0, eSpeak 1.48 + MBROLA). Piper-specific prior art (mflow888, VoiceGarden, willwade, OpenEvv) is covered in `docs/research/02-piper-and-prior-art.md`.

---

## 7. Installer practice for SAPI voices

### 7.1 The steps every working installer performs [SRC, DOC, EMP]

1. Elevate (`PrivilegesRequired=admin`): HKLM writes and the machine-wide COM registration are unavoidable (section 4.4).
2. Copy the **x64 DLL and the x86 DLL to different paths** (`bin\x64\`, `bin\x86\`; IVONA: `platforms\x86_64-pc-win64\` and `platforms\i686-pc-win32\`), plus the helper/data. The registered path is absolute: moving files later breaks the voice (NaturalVoiceSAPIAdapter and Lej77 both warn).
3. Register the COM class once per bitness - either run the bitness-matching `regsvr32 /s` (`%SystemRoot%\System32\regsvr32.exe` is 64-bit, `%SystemRoot%\SysWOW64\regsvr32.exe` 32-bit; a 32-bit DLL's `DllRegisterServer` writing `HKLM\Software\Classes\CLSID` is redirected into `WOW6432Node` automatically) or write the `InprocServer32` keys yourself.
4. Write the **token keys into both registry views**, same key name, `CLSID` pointing at the same engine CLSID (IVONA stores per-bitness paths as extra values inside each view's token).
5. Optionally write the `UI\EngineProperties\CLSID` sub-key (the Settings button) in both views.
6. Runtime: the DLL is loaded into arbitrary hosts, so link the CRT **statically (`/MT`)** or ship the redistributable (`Lej77`'s dynamically linked Rust DLLs need the VC++ runtime installed; the probe DLLs built `/MT` ran in PowerShell and in the test clients with nothing else installed).
7. Uninstall: `regsvr32 /u` (or `DllUnregisterServer`) for each DLL, delete the token keys in both views, stop helper processes first (Outloud's `[UninstallRun]` calls `outloud_host.exe --shutdown`).
8. Upgrades: engine DLLs are loaded into running programs (NVDA, browsers, games). Inno Setup uses the Windows Restart Manager to detect, close and restart applications holding files it must replace (`CloseApplications=yes` is the default); otherwise use `restartreplace`/`uninsrestartdelete`. Stop your own helper process before replacing files (`PrepareToInstall` in `outloud.iss`).
9. Do not set the user's default voice or other per-user state from the elevated installer: Inno's docs say per-user files and settings are the application's own business, and the compiler warns about HKCU in admin mode; when a standard user elevates with another admin account, HKCU is that admin's hive.

### 7.2 Inno Setup specifics [DOC jrsoftware.org/ishelp, SRC outloud.iss]

- `regserver` (a `[Files]` flag): Setup calls the file's `DllRegisterServer` and the uninstaller calls `DllUnregisterServer`. The entry's bitness (the install mode's default, overridable with the `32bit` / `64bit` flags) decides whether the 32-bit or the 64-bit `regsvr32.exe` is used. Registration happens as the last step of installation (or at next boot if files are being replaced on restart).
- `ArchitecturesInstallIn64BitMode=x64compatible` turns on 64-bit install mode (`{app}` under `Program Files`, `[Registry]` defaults to the **64-bit view**, uninstall key in the 64-bit view); `x64compatible` is the identifier used by `outloud.iss` and by the current docs (`x64os` is the current name of what was called `x64` before Inno Setup 6.3; `x64` survives as a deprecated alias). Entries default to the install mode's bitness and are overridden per entry: `[Files]`/`[Run]` with `32bit`/`64bit`, `[Registry]` with a root suffix: `HKLM64` / `HKLM32` (the 64 suffix works only on 64-bit Windows).
- Pattern (from `outloud-sapi5\installer\outloud.iss`, shown as an illustration only):

```
[Setup]
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
[Files]
Source: "...\x86\PiperSapi.dll"; DestDir: "{app}\bin\x86"; Flags: ignoreversion regserver 32bit
Source: "...\x64\PiperSapi.dll"; DestDir: "{app}\bin\x64"; Flags: ignoreversion regserver 64bit; Check: Is64BitInstallMode
[Registry]
Root: HKLM64; Subkey: "SOFTWARE\Microsoft\Speech\Voices\Tokens\PiperTTS"; ValueType: string; ValueData: "Piper TTS"; Flags: uninsdeletekey
Root: HKLM32; Subkey: "SOFTWARE\Microsoft\Speech\Voices\Tokens\PiperTTS"; ValueType: string; ValueData: "Piper TTS"; Flags: uninsdeletekey
```

(Further `Attributes`, `UI\EngineProperties` and vendor values are repeated per root.) The docs list `noregerror` (suppress registration error dialogs) and `sharedfile` (separate 32/64-bit `SharedDLLs` keys) as the other relevant flags. The design spec uses Inno Setup 6.7.3; the current release is 7.x, whose docs state that 32-bit Setup can only register type libraries in the 32-bit view - irrelevant here (no type library). [DOC]
- Hand-rolled equivalents for testing without Inno: `reg add "HKLM\SOFTWARE\Microsoft\Speech\Voices\Tokens\PiperTTS" /ve /d "Piper TTS" /f /reg:64` and again with `/reg:32`; `"%SystemRoot%\System32\regsvr32.exe" /s <x64 dll>` and `"%SystemRoot%\SysWOW64\regsvr32.exe" /s <x86 dll>`. (NaturalVoiceSAPIAdapter's installer is just a GUI around `regsvr32 /s` per bitness; RHVoice uses one MSI per bitness.)

### 7.3 Verifying that a voice is visible (commands tested on this machine) [EMP]

```powershell
# registry, both views
reg query "HKLM\SOFTWARE\Microsoft\Speech\Voices\Tokens" /reg:64
reg query "HKLM\SOFTWARE\Microsoft\Speech\Voices\Tokens" /reg:32
# from a 64-bit and a 32-bit host (each loads its own bitness of the engine):
$ps64 = "$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe"
$ps32 = "$env:WINDIR\SysWOW64\WindowsPowerShell\v1.0\powershell.exe"
$sb = { $ProgressPreference = 'SilentlyContinue'; Add-Type -AssemblyName System.Speech;
        (New-Object System.Speech.Synthesis.SpeechSynthesizer).GetInstalledVoices() | ForEach-Object { $_.VoiceInfo.Name } }
& $ps64 -NoProfile -Command $sb
& $ps32 -NoProfile -Command $sb
# native SAPI (what Narrator/NVDA/Balabolka use); also shows the Settings-button state per voice:
$sb2 = { $ProgressPreference = 'SilentlyContinue'; $v = New-Object -ComObject SAPI.SpVoice
         foreach ($t in $v.GetVoices()) { $v.Voice = $t; '{0} | {1} | settings={2}' -f $t.GetDescription(), $t.Id, $v.IsUISupported('EngineProperties') } }
& $ps64 -NoProfile -Command $sb2
& $ps32 -NoProfile -Command $sb2
```

`System.Speech` reports `VoiceInfo.Name` = `Attributes\Name`, `Id` = the token key name, `Culture` from `Language`; SAPI's `GetDescription()` is the token's default value. Neither lists `Speech_OneCore` voices. `research\sapi-probe\enum_voices.ps1` runs the whole set in both bitnesses. Setting `$v.Voice = $t` instantiates that voice's engine in the PowerShell process (the module list then shows which DLL bitness loaded). Also useful: `TtsApplication` (Microsoft sample, `...\ttsapplication`) or `gexgd0419/TTSApplicationSample` for events, and a real NVDA (SAPI 5 driver, 64-bit and `sapi5_32`).

### 7.4 Antivirus, SmartScreen, signing [DOC, 2nd]

- No SAPI mechanism requires a signed engine (the unsigned probe DLLs loaded and spoke on Windows 10).
- SmartScreen: an unsigned installer shows the "Windows protected your PC" screen and **must rebuild reputation for every new version**; the page also states that EV certificates no longer bypass SmartScreen; Store distribution avoids it. **On Windows 11, Smart App Control blocks unsigned files that lack a positive reputation, and its signature checks cover all executable files, not only downloaded ones** - that includes an unsigned helper `.exe` and DLLs. Artifact Signing (formerly Trusted Signing) is Microsoft's recommended non-Store route (from US$9.99/month). The design's plan (ship unsigned, tell the user to choose More info > Run anyway) is workable on Windows 10, weaker on Windows 11 with Smart App Control on. [DOC smartscreen-reputation]
- Field report: an open NaturalVoiceSAPIAdapter issue reports Windows Defender flagging the release ZIP as a virus - expect false positives for unsigned multi-DLL bundles. [2nd]

---

## 8. Gotchas

**Audio and control flow**

1. **One giant `Write` makes Stop unusable**: 5 s in one call -> stop honoured 3,518 ms late; 20 ms writes -> 43-128 ms. Use <= 100 ms slices and `GetActions` before each. [EMP]
2. **Not honouring `SPVES_ABORT`** leaves NVDA/Balabolka's cancel hanging; after abort return `S_OK`, not an error. [EMP, SRC]
3. **Do not infer Stop from `Write`'s result**: a Write interrupted by Stop returned `S_OK` and left `*pcbWritten` unset. Re-poll `GetActions`. `SP_AUDIO_STOPPED` (`0x00045065`) is a *success* HRESULT; `FAILED()` does not catch it. [EMP, HDR]
4. **`Speak` returns up to ~0.5 s before the audio ends** (SAPI buffers ahead); do not use the return as "playback finished" and do not free anything SAPI may still need - the audio is already copied, but the end-of-speech event comes later. [EMP]
5. **SAPI applies no volume/rate/pitch to your audio.** Scale samples yourself: `GetVolume()/100 * State.Volume/100`; clamp rate to `-10..10` after adding `GetRate()`. [EMP]
6. **Honour `SPVA_Silence`** (write `SilenceMSecs` of zeros in chunks; `ulTextLen` is 0 for these fragments); NVDA's `<silence msec>` and SSML `<break>` produce them. [EMP]
7. **Return immediately for empty / bookmark-only input** (cancel = `Speak(L"", PURGE)` arrives as an empty-text fragment). No helper start-up, no waiting; queue bookmark events at offset 0. [EMP; bookmark-only requests: SRC]
8. **Do not block on slow start-up without polling `GetActions`**: a stop can arrive while you wait for the helper. [derived from EMP]
9. **`pOutputSite` and the fragment list are valid only inside `Speak`.** Text is not NUL-terminated; whitespace is preserved; do not edit the buffers. [DOC, EMP]

**Events**

10. `ullAudioStreamOffset` is in **bytes**, sample-aligned, **relative to the start of this `Speak` call**; SAPI rebases. [DOC, EMP]
11. Word/sentence events: **`wParam` = length, `lParam` = offset** - the Porting Guide's table is reversed. Offsets are into the original text *including markup*: `ulTextSrcOffset + offset-in-fragment`. If you normalise text (numbers, abbreviations), map positions back. `ulTextSrcOffset` of Silence/Bookmark fragments is not a reliable text position (SAPI-XML: tag start; SSML: name offset; SSML break: 0). [DOC, EMP]
12. **Test the interest mask with `SPFEI(SPEI_x)` / `1ui64 << SPEI_x`**, never with the enum value (RHVoice's `& SPEI_WORD_BOUNDARY` is a latent bug). Do not send `SPEI_START_INPUT_STREAM`, `END_INPUT_STREAM`, `VOICE_CHANGE`, `TTS_AUDIO_LEVEL` (SAPI does). Queue an event **before** the `Write` of the audio it refers to; keep offsets non-decreasing. [DOC, SRC, EMP]
13. Bookmark: `elParamType = SPET_LPARAM_IS_STRING`, `wParam = _wtol(name)`, `lParam` = NUL-terminated copy of the name (the fragment text is not NUL-terminated); SAPI copies it. NVDA's index tracking depends on these events and `SPEI_END_INPUT_STREAM`. [EMP, SRC]
14. File-stream output with `ISpStream` produced no events for any voice in the test client; develop event code against the real audio device (silent audio is fine). [EMP]

**Fragments**

15. One application `Speak` becomes several engine `Speak` calls (around `<lang>`, part-of-speech and context changes); no state may survive between calls except connections; byte offsets restart. [EMP]
16. `<lang>` fragments (`LangID != 0`) arrive in their own call even for a voice that does not match; a single-language voice still speaks the text. `ParseUnknownTag` fragments hold the raw tag (with `<`, `>` and sometimes trailing whitespace) - never speak them. [EMP]
17. Only `SPF_NLP_SPEAK_PUNC` reaches you; nothing tells you whether the input was XML, SSML or plain. Plain text that merely contains `<` is passed literally unless the application set `SPF_IS_XML`. [DOC, EMP]
18. Rate scale is engine-defined; adopt `3^(n/10)` and document it. Pitch has no standard scale. [DOC, SRC]

**COM, threads, crashes**

19. `ThreadingModel=Both`, always. `Apartment`/`Free`/`Neutral`/none each fail in some client apartment (`0x8000FFFF`). [EMP]
20. The engine object is touched by **two threads** (client + SAPI worker) and `GetOutputFormat`/`GetObjectToken` overlap `Speak`. Locks or atomics; no thread-affine state. [EMP]
21. **Never let an exception or access violation leave a COM method** - the host process dies (exit `0xC0000005` / `0xC0000409`). `catch (...)` at every entry; no work in `DllMain`; `DllCanUnloadNow` honest. [EMP]
22. `GetOutputFormat` must accept `NULL, NULL`, must `CoTaskMemAlloc` the result, and `Speak` receives *your* format, not the target. [EMP, DOC]
23. `SetObjectToken` runs inside the application's `SetVoice`; if Piper is the default voice it runs in every program's start-up. Keep it to a few registry reads. [EMP]
24. SAPI queries an **undocumented IID** (`{2D0FA0DB-AEA2-4AE2-9F8A-7AFC7794E56B}`) on your object; `E_NOINTERFACE` is the right answer. [EMP]

**Registry and enumeration**

25. **No HKCU voices**: not enumerated, and instantiation of an HKCU token with an unlisted CLSID fails with `E_ACCESSDENIED`. Install in HKLM, both views. [EMP]
26. Same token key name in both views; the CLSID registered in both views; a token in only one view is invisible to the other bitness. `DefaultTokenId` is an HKLM path resolved in the reader's view. [EMP, DOC]
27. Three names: `(Default)` (control panel, `GetDescription`), `Attributes\Name` (`System.Speech`), key name (`Id`). Keep them aligned; never rename the key in an update. [EMP]
28. `Language` = hex LCID list (`809;409`), no `0x`; without it the voice never matches a language filter. `Age`, `Gender` values must be the documented words. [DOC, EMP]
29. A token enumerator that returns an error breaks voice enumeration for **every** program on the machine; swallow errors, cache, return `S_OK`. [SRC]
30. **COM ignores `HKCU\Software\Classes` in elevated processes**; run test clients un-elevated (or register machine-wide). Don't test per-user COM from an admin shell. [EMP, DOC]

**Settings UI**

31. No `UI\EngineProperties` key (or `IsUISupported` -> FALSE) = greyed-out Settings. A new UI-class instance is built per call, without `SetObjectToken`; derive everything from `pToken`. [EMP]
32. The Text to Speech control panel is 64-bit `rundll32` + 64-bit `sapi.cpl`, normally **non-elevated** (derived, not measured): HKLM writes fail with access denied; store settings per-user. `DisplayUI` blocks the caller - pump messages if you wait on a child process. A 32-bit `sapi.cpl` exists separately. [EMP, DOC]
33. "Preview Voice" in `sapi.cpl` presumably goes through the normal `Speak` path (UNVERIFIED, as are its exact text and flags) - first-audio latency and an engine that is slow to start are very visible there.

**Installer / OS**

34. Running programs lock the DLL: use Restart Manager (`CloseApplications`) or restart-replace, stop the helper, and warn. [DOC, SRC]
35. SmartScreen/Smart App Control on unsigned installers/executables; AV false positives on unsigned bundles. [DOC, 2nd]
36. The elevated installer must not write the user's HKCU preferences (wrong hive when elevated by another account). [DOC]
37. Use `/MT` for the engine DLLs (arbitrary hosts, arbitrary CRTs). [SRC]

---

## 9. The engine contract in twelve lines (derived from sections 1-3)

1. One COM class: `ISpTTSEngine` + `ISpObjectWithToken` (+ `ISpTokenUI`); class factory + `DllGetClassObject`/`DllCanUnloadNow`; `Both`.
2. `SetObjectToken`: store the token (AddRef), read a few values, return. No I/O beyond the registry, no helper start.
3. `GetOutputFormat`: always PCM 16-bit mono 22,050 Hz, `SPDFID_WaveFormatEx`, `CoTaskMemAlloc`; tolerate NULLs.
4. `Speak`: mask `dwSpeakFlags` to `SPF_NLP_SPEAK_PUNC`; if there is no speakable text and no bookmark, return `S_OK`.
5. Walk the fragment list; per fragment combine `GetRate()+RateAdj`, `GetVolume()*Volume`; handle Speak/SpellOut/Pronounce (text), Silence (zeros), Bookmark (event), ignore ParseUnknownTag/Section.
6. Before every `Write`, `GetActions()`: ABORT -> stop, `S_OK`; SKIP -> `GetSkipInfo` + `CompleteSkip(n)`; RATE/VOLUME -> re-read.
7. Write <= 100 ms slices; ignore `pcbWritten`; count bytes yourself from 0 at the start of each `Speak`.
8. Events only if in `GetEventInterest()`; queue each before the audio it refers to; word/sentence `wParam` length, `lParam` original-text offset; bookmark as string event.
9. Never send start/end-of-stream events; never keep `pOutputSite` or fragment pointers after returning.
10. Every entry point `try/catch(...)`; shared state locked; `GetOutputFormat`/`GetObjectToken` lock-free.
11. Settings: separate per-user storage (HKCU / AppData); read per `Speak`; the UI class must work from `pToken` alone and block until closed.
12. Register: HKLM token in both views (+ `UI\EngineProperties`), CLSID in both views, by an elevated installer.

---

## 10. Open questions / unverified

1. **What `sapi.cpl` passes to `DisplayUI`/`IsUISupported`** (`hwndParent`, `pszTitle`, `punkObject`, `pvExtraData`), and what "Preview Voice" sends to `Speak` (text, XML flags). Needs a machine-wide probe registration (5.6) - not done because it modifies HKLM.
2. Whether **Narrator** needs anything beyond the classic registration for a *third-party* voice, and whether a `Speech_OneCore` token would be picked up by Narrator, Settings, Chrome/Firefox. Evidence says classic-only is enough for Narrator (Microsoft guide, Lej77 README) but it was not tested here (no machine-wide registration, Narrator not run).
3. **Windows 11** behaviour (Smart App Control with an unsigned helper, Narrator changes, any change in the `UserTokens` check) - everything measured is Windows 10 Pro 19045, `sapi.dll` 5.3.24006.
4. **Real clients**: NVDA (both drivers), JAWS, Balabolka, games were not run against the probe; the probe was exercised with its own SAPI client (x86 and x64, STA and MTA), PowerShell automation and `System.Speech`.
5. **Exotic `GetOutputFormat` results** (8-bit, A-law/ADPCM, float32, >48 kHz): untested; keep to 16-bit PCM mono at 16/22.05/24 kHz.
6. `SPEI_VISEME`/`SPEI_PHONEME` engine events and `SPVA_Section`: not exercised. The meaning of `END_INPUT_STREAM.wParam = 1` on a purged stream is undocumented.
7. The undocumented IID `{2D0FA0DB-AEA2-4AE2-9F8A-7AFC7794E56B}` queried on the engine - unidentified (harmless).
8. Exact size/behaviour of SAPI's output buffer (observed ~22 KB ahead at 22.05 kHz mono, i.e. ~0.5 s, for the default device); other devices/formats may differ.
9. Whether `S_FALSE` from `IsUISupported` with `*pfSupported = TRUE` greys the button (the docs read that combination as: the UI exists, but not for the parameters given).
10. The mechanism behind the HKCU rejection is inferred from `SPREG_SAFE_USER_TOKENS` plus measurements; no Microsoft page documents `HKLM\...\Speech\UserTokens`.
11. A 32-bit-only token (no 64-bit view) and the reverse were not tested directly (HKLM writes avoided); the behaviour follows from WOW64 redirection and from IVONA/Microsoft registering both.
12. Pronunciation/lexicon integration (`SPVA_Pronounce` with SAPI phoneme ids -> espeak phonemes, `ISpLexicon`) is out of scope here.

---

## Appendix A - the throwaway probe (`research\sapi-probe\`)

Not product code. A raw-COM engine (`sapiprobe.cpp`, `sapiprobe.def`) that logs, per call, the thread id, apartment, and every argument SAPI passes (fragments, flags, formats, token values, UI parameters), writes tone/silence in 20 ms chunks while polling `GetActions`, emits sentence/word/bookmark events, and has switches (special words in the text) for a 5 s single `Write`, `pcbWritten=NULL`, a `GetActions` micro-benchmark, `E_FAIL`, an access violation and a C++ throw; plus `sapiclient.cpp` (drives `ISpVoice` as an application would: STA/MTA, sync/async, pause, purge, rate/volume, skip, queue, multiple voices, UI calls, file/device output with any `SPSTREAMFORMAT`, prints the events the *application* receives) and PowerShell drivers. Build with `build.bat` / `build_client.bat` (VS 2026 `vcvarsall`, outputs to `out\x64`, `out\x86`; `/MT`). `probe_reg.ps1 -Action Install -Model Both` registers the probe per-user (HKCU CLSID + a token under `HKCU\...\Voices\Tokens\ZZ_SapiProbe`, removed again by `-Action Remove`); `run.ps1` launches the client **un-elevated through `explorer.exe`** (the Claude Code shell is elevated, and COM ignores HKCU class registrations when elevated) and prints client output, engine log and WAV header. The client wraps the HKCU key in an `ISpRegDataKey` and gives the token an HKLM-style id (4.4) so that SAPI will instantiate it without admin rights. `enum_voices.ps1`, `hkcu_token_tests.ps1`, `attr_query_test.ps1`, `matrix.ps1` reproduce the registry/threading/attribute results. Everything it created in the registry was removed (HKCU `Speech\Voices` is back to `DefaultTokenId`/`DefaultTTSRate`); no HKLM key was written.

| Experiment | Result | Section |
|---|---|---|
| ThreadingModel x client apartment, x64 (5 x 2) and x86 (`Both`, `Apartment`) | only `Both` works in both; 4 combinations fail with `0x8000FFFF` | 3.1 |
| Fragment dump for SAPI XML, SSML, plain, `SVSFIsNotXML` | tables in 1.6; split into 3 engine `Speak` calls | 1.6, 1.7 |
| `dwSpeakFlags` for 8 application flag combinations | only `0x0`/`0x40` reach the engine | 1.3 |
| Events as seen by the application (device output, MTA client) | sentence/word `wParam`=len, `lParam`=pos; offsets bytes, rebased; bookmark string copied; START/END by SAPI | 2.4 |
| Stop latency: 20 ms chunks vs one 5 s `Write`; stop while paused; pause | 43-128 ms vs 3,518 ms; `Write` blocks while paused; stop returns `S_OK` w/o `pcbWritten` | 2.3 |
| Live `SetRate/SetVolume`; `Skip`; two queued `Speak`s; two voices | `GetActions` bits 0xC / 0x2; `GetOutputFormat` overlaps `Speak`; devices serialise voices | 2.2, 3.2 |
| `SetVolume` 100/40/10 -> WAV SHA-1 | identical: SAPI does not scale audio | 1.8 |
| WAV output as 8 kHz 8/16-bit, 44.1/48 kHz stereo | SAPI converts; engine always receives its own 22.05 kHz format in `Speak` | 2.5 |
| UI: `IsUISupported`/`DisplayUI` through token and voice | new instance per call, no `SetObjectToken`, `pToken` = voice token, synchronous | 5.3 |
| `E_FAIL`, access violation, C++ throw in `Speak` | error propagates; the other two kill the host | 3.4 |
| HKCU token: enumeration, instantiation, whitelist, `Language` query matrix | not listed; `E_ACCESSDENIED` unless whitelisted; `409;9` semantics | 4.3, 4.4 |
| IVONA registry dump, both views; `Speech_OneCore` tree; control-panel item command; PE machine types | sections 4.1, 4.8, 5.4 | 4, 5 |

---

## Sources

Microsoft (Learn / MSDN, archived SAPI 5.3/5.4 unless noted):
- TTS Engine Vendor Porting Guide: https://learn.microsoft.com/en-us/previous-versions/windows/desktop/ee431802(v=vs.85)
- Object Tokens and Registry Settings: https://learn.microsoft.com/en-us/previous-versions/windows/desktop/ee431801(v=vs.85)
- ISpTTSEngine::Speak https://learn.microsoft.com/en-us/previous-versions/windows/desktop/ms719574(v=vs.85) ; ::GetOutputFormat .../ms719572(v=vs.85)
- ISpTTSEngineSite .../ms719560(v=vs.85) ; ::Write .../ms719570 ; ::GetActions .../ms719563 ; ::GetRate .../ms719565 ; ::GetVolume .../ms719569 ; ::GetSkipInfo .../ms719567
- ISpEventSink::AddEvents .../ms717846 ; ::GetEventInterest .../ms717847 ; SPEVENTENUM .../ms717254 ; SPEVENT .../ms720434 ; SPEVENTLPARAMTYPE .../ms717255 ; SPEAKFLAGS .../ms717252
- XML TTS Tutorial .../ms717077(v=vs.85)
- ISpTokenUI .../ee413460 ; ::DisplayUI .../ee413461 ; ::IsUISupported .../ee413462 ; SPDUI_EngineProperties .../ms717312 and .../ee431890 ; Engine User Interfaces .../ee431897 ; SpVoice.DisplayUI .../ee125636 ; ISpVoice::SetOutput (5.4) .../ee125017
- Windows Embedded CE 6.0: ISpTTSEngine https://learn.microsoft.com/en-us/previous-versions/windows/embedded/ee487085(v=winembedded.60) ; Speech Synthesis API and DDI .../ee485595(v=winembedded.60)
- HKEY_CLASSES_ROOT key: https://learn.microsoft.com/en-us/windows/win32/sysinfo/hkey-classes-root-key
- SpeechSynthesizer (WinRT): https://learn.microsoft.com/en-us/uwp/api/windows.media.speechsynthesis.speechsynthesizer
- Narrator, Chapter 7: https://support.microsoft.com/en-us/windows/chapter-7-customizing-narrator-ce950246-c915-0d44-9be6-fb474387a285
- SmartScreen reputation: https://learn.microsoft.com/en-us/windows/apps/package-and-deploy/smartscreen-reputation
- Microsoft Q&A, "Add new TTS technology/project (Coqui / Piper TTS) to SAPI": https://learn.microsoft.com/en-us/answers/a/1387926
- Speech SDK 5.1 download: https://www.microsoft.com/en-us/download/details.aspx?id=10121
- Local: Windows SDK 10.0.26100.0 `um\{sapi.h, sapiddk.h, sphelper.h, sperror.h, spuihelp.h}`; this machine's registry (`HKLM\SOFTWARE\Microsoft\Speech`, `...\Speech_OneCore`, IVONA token/CLSID, control-panel CLSID `{D17D1D6D-CC3F-4815-8FE3-607E7D5D10B3}`).

Inno Setup help: https://jrsoftware.org/ishelp/topic_filessection.htm , topic_registrysection.htm , topic_entrybitness.htm , topic_setup_architecturesinstallin64bitmode.htm , topic_archidentifiers.htm , topic_32vs64bitinstalls.htm , topic_admininstallmode.htm , topic_setup_closeapplications.htm

NVDA: user guide https://download.nvaccess.org/documentation/userGuide.html ; changes (2026.1) https://download.nvaccess.org/documentation/changes.html ; PR #19432 https://github.com/nvaccess/nvda/pull/19432 ; `source/synthDrivers/sapi5.py` https://raw.githubusercontent.com/nvaccess/nvda/master/source/synthDrivers/sapi5.py

Other: Mozilla bug 1544143 https://bugzilla.mozilla.org/show_bug.cgi?id=1544143 ; Genesys, "Configure the SAPI TTS voice on the CIC server" https://help.genesys.com/pureconnect/versions/2019r2/mergedprojects/wh_tr/mergedprojects/wh_tr_tts/desktop/configure_the_sapi_tts_voice_on_the_cic_server.htm ; Piper discussion #577 https://github.com/rhasspy/piper/discussions/577 ; NaturalVoiceSAPIAdapter issues https://github.com/gexgd0419/NaturalVoiceSAPIAdapter/issues

Reference repositories (clone paths in section 6): https://github.com/microsoft/Windows-classic-samples , https://github.com/espeak-ng/espeak-ng , https://github.com/RHVoice/RHVoice , https://github.com/gexgd0419/NaturalVoiceSAPIAdapter (+ `.wiki.git`), https://github.com/joshknnd1982/outloud-sapi5 , https://github.com/Lej77/windows-text-to-speech , https://github.com/gexgd0419/TTSApplicationSample , https://github.com/gozaltech/espeak-ng-sapi , https://github.com/datajake1999/SAPI5IBMTTS , https://github.com/AssisitveAI/SAPI_SuperTonic3 , https://github.com/Mahmood-Taghavi/eSpeakPlus
