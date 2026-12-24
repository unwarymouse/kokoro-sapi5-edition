# Kokoro TTS for Windows (SAPI 5 edition)

## What it is

Kokoro TTS adds a voice called "Kokoro TTS" to every Windows program that uses SAPI 5 voices: the Speech
control panel, screen readers such as NVDA, reading programs such as Balabolka, and many games. The voice is
spoken by Kokoro-82M, a neural text-to-speech model by hexgrad that runs on your own computer, on the
processor, with no internet connection. The installer includes the model and all 41 of its voices for
American and British English, Spanish, French, Italian, Brazilian Portuguese and Hindi. Kokoro TTS is free
software under the GNU GPL v3.

It is a sibling of [Piper TTS for Windows (SAPI 5 edition)](https://github.com/unwarymouse/pipertts-sapi5-edition)
and works the same way. The two can be installed side by side: each has its own voice entry, programs and
settings. Piper is lighter on the processor; [benchmark.md](benchmark.md) compares them.

<picture>
  <source media="(prefers-color-scheme: light)" srcset="docs/images/voice-tab-light.png">
  <img src="docs/images/voice-tab.png" alt="The Voice tab of Kokoro TTS Voice Settings" width="525">
</picture>

## Install

You need:

- 64-bit Windows 10 or Windows 11.
- About 1 GB of free disk space while installing: the installer is about 326 MB, and Kokoro TTS takes about
  393 MB once installed (the model alone is 325 MB).
- Memory: the voice host, the background program that runs the model, uses about 425 MB while it waits and up
  to about 875 MB while it speaks long text (measured on the developer's computer).
- No graphics card: Kokoro TTS runs on the processor only.

Nothing else has to be installed first.

1. Download `KokoroTTS-Setup-1.1.5.exe` from the
   [Releases page](https://github.com/unwarymouse/kokoro-sapi5-edition/releases).
2. Run it. When Windows asks whether the app may make changes to your device, answer Yes: the voice is
   installed for everyone who uses the computer.
3. Click Next on each page. On the licence page, choose "I accept the agreement" first. The suggested folder,
   `C:\Program Files\Kokoro TTS`, is fine. The page "Select Additional Tasks" offers "Make Kokoro TTS my
   default Windows voice"; it is off unless you tick it.
4. On the last page, leave "Open Kokoro TTS Voice Settings" ticked and click Finish. In the window that opens,
   press Speak to hear the voice.

**"Windows protected your PC".** The installer is not code-signed, so Microsoft Defender SmartScreen may show
this message instead of starting it. Click "More info", then "Run anyway". The message comes back for every
new version.

**Smart App Control (Windows 11).** When Smart App Control is on, Windows may block the installer, and the
voice's own programs, without offering "Run anyway". The only ways around it are to turn Smart App Control
off (Windows Security → App & browser control → Smart App Control settings; read Windows' own warning there
first) or to wait for a signed release.

**Running the installer again** repairs or updates Kokoro TTS and keeps your settings. It stops the voice host
before it copies the files, but it never closes a program that is using the voice (a screen reader, for
example). Such a program keeps speaking with the old version until you close it and open it again; programs
you start after the update use the new one. Windows does not have to be restarted for that.

## Use it

Programs list the voice as **Kokoro TTS**. Which of the 41 Kokoro voices it speaks with is chosen in Kokoro
TTS Voice Settings (next section); the choice applies to every program.

**Speech control panel.** Press Windows+R, type `control /name Microsoft.TextToSpeech` and press Enter (or, in
Control Panel: Ease of Access → Speech Recognition → Text to Speech). Choose Kokoro TTS under "Voice
selection" and press "Preview Voice". The Settings... button beside the voice opens Kokoro TTS Voice
Settings. Pressing OK while Kokoro TTS is chosen also makes it the default voice for programs that use the
Windows default.

**NVDA.** Open the NVDA menu (NVDA+N) → Preferences → Settings → Speech. Under Synthesizer press Change...
(NVDA+Ctrl+S opens this directly), choose "Microsoft Speech API version 5" and press OK. Then choose Kokoro TTS
under Voice. NVDA's rate and volume settings work; its pitch setting has no effect.

**Balabolka and other programs.** Choose Kokoro TTS in the program's voice list (in Balabolka, on the SAPI 5
tab). Programs built on `System.Speech` or the `SAPI.SpVoice` object find it the same way.

**32-bit programs** (older NVDA versions, many games and older reading programs) work too: the installer puts in
a 32-bit and a 64-bit half of the voice, and both talk to the same 64-bit voice host.

**Narrator** may list Kokoro TTS among its voices too (Settings → Accessibility → Narrator; on Windows 10,
Settings → Ease of Access → Narrator). This is not guaranteed. Windows Settings' own speech page and
Microsoft Edge's Read aloud list only Microsoft's newer voices, never SAPI 5 voices such as Kokoro TTS.

**PowerShell.** This speaks a sentence, then writes another into a WAV file:

```powershell
Add-Type -AssemblyName System.Speech
$s = New-Object System.Speech.Synthesis.SpeechSynthesizer
$s.SelectVoice('Kokoro TTS')
$s.Speak('Hello from Kokoro TTS.')
$s.SetOutputToWaveFile("$env:USERPROFILE\Desktop\kokoro.wav")
$s.Speak('This sentence goes into a file.')
$s.Dispose()
```

## Kokoro TTS Voice Settings

This window chooses the voice, its speed and volume, and holds the rules that change what the voice says.
Open it from:

- the Start menu: Kokoro TTS → Kokoro TTS Voice Settings;
- the Settings... button in the Speech control panel, while Kokoro TTS is chosen there;
- the installer's last page.

Changes take effect from the next thing a program says; nothing needs restarting. Your settings belong to
your Windows user account. OK saves and closes, Apply saves, Cancel closes without saving. Ctrl+Tab switches
between the two tabs, Voice and Speech text. The window is dark when Windows is set to Dark (Settings →
Personalization → Colors) and light otherwise; a High Contrast theme always wins.

When the window opens it checks the active voice: it starts the voice host (the first time takes a second
or two) and then says "Voice ready:" and the voice's name below the tabs, or what is wrong.

### Voice tab

- **Voices**: the 41 voices and the ones you added, with language, gender and quality ("Added" for yours). Click a column heading to sort by it.
  "(active)" marks the voice Kokoro TTS speaks with, and the line above the list names it.
- **Use selected voice**: makes the selected voice the active one (OK or Apply saves it).
- **Test voice**: speaks the text from "Text to speak" (below the tabs) with the voice selected in the list,
  even when it is not the active one, at the speed, volume boost and pause the tab shows, saved or not. It
  plays the voice directly, so the Speech text rules are not applied; Speak below the tabs tests everything
  together, through Windows speech. Selecting a voice of another language puts a sentence in that language
  into "Text to speak", unless you typed your own.
- **Add voice**: adds a voice made with Kokoro Voice Trainer. Choose the voice's zip as it is: Kokoro TTS
  unpacks it, tries it, and Windows asks for permission to copy it into the `voices` folder of the program
  folder. Then press Use selected voice and OK. See [Voices of your own](#voices-of-your-own).
- **Remove voice**: deletes the selected voice, when it is one you added.
- **Refresh**: reads the voice list again.
- **Speed**: in steps of 0.1× (Page Up and Page Down move 0.5×); the label beside it shows the result, for
  example "1.5× faster". A program's own speed setting multiplies with this one. Kokoro TTS keeps the
  result between 2× slower and 2× faster: the slider goes to 3.0× either way, but the combined speed is held
  inside that range. Reset returns to Normal.
- **Volume boost**: 0 to 200 %, where 100 % is the voice's normal level. Above 100 % a limiter keeps loud
  passages from distorting; at 0 % (Off) the voice is silent. Reset returns to 100 %.
- **Pause between sentences**: in milliseconds (200 at first).
- **Quick start**: how soon speech starts when a program sends a long first sentence. Kokoro speaks a piece
  of text only once it has synthesized all of it, so a long sentence keeps you waiting longer than a short
  one. Quick start cuts the first sentence of each request into a short first part, at a comma or before a
  word such as "and", "which" or "with", and synthesizes the rest while that part plays.
  - **Off: the whole first sentence first**: no cut. The sentence sounds as one, and you wait for all of it.
  - **Balanced: start after a few words** (the default): the first part is about a second and a half of
    speech.
  - **Fastest: start at once**: the first part is about a second of speech.

  The trade-off: Kokoro sets the melody of each part on its own, so where a sentence is cut away from a comma
  you may hear a small break or a slightly different tone, as if the sentence started again. Only a request's
  first sentence is cut (and the parts after it grow quickly back to whole sentences), only sentences long
  enough are cut, and a cut needs at least four words on each side. Choose Off if the joins bother you more
  than the wait.

The voices and their quality grades, as hexgrad's voice list gives them (A is best; "-" means hexgrad gives
no grade):

| Language | Female | Male |
|---|---|---|
| English (United States), 20 | Heart A, Bella A-, Nicole B-, Aoede C+, Kore C+, Sarah C+, Alloy C, Nova C, Sky C-, Jessica D, River D | Fenrir C+, Michael C+, Puck C+, Echo D, Eric D, Liam D, Onyx D, Santa D-, Adam F+ |
| English (United Kingdom), 8 | Emma B-, Isabella C, Alice D, Lily D | Fable C, George C, Lewis D+, Daniel D |
| Spanish (Spain), 3 | Dora - | Alex -, Santa - |
| French (France), 1 | Siwis B- | |
| Italian, 2 | Sara C | Nicola C |
| Portuguese (Brazil), 3 | Dora - | Alex -, Santa - |
| Hindi, 4 | Alpha C, Beta C | Omega C, Psi C |

Heart (American English) is the voice Kokoro TTS starts with.

### Voices of your own

A voice you added lies in `C:\Program Files\Kokoro TTS\voices\<id>\`, with its own model `<id>.onnx` and its
style file `<id>.bin`. You can also put such a folder there by hand. The id says what the voice is, as with
Kokoro's own: `am_tom` is an American (a) man (m) named Tom, `bf_anna` a British (b) woman (f). The other
first letters are e Spanish, f French, h Hindi, i Italian and p Brazilian Portuguese.

- Each such voice has a model of its own, about 325 MB on disk and some 400 MB in memory while it speaks.
  Changing between it and another voice takes about a second the first time.
- Its English is pronounced by eSpeak NG alone, as Kokoro Voice Trainer trains it, not by the dictionaries
  Kokoro's own voices use.
- Updating Kokoro TTS keeps the voices you added; the uninstaller asks whether to delete them.
- If an added voice cannot speak (damaged files, or not enough memory), the default voice speaks instead, and
  `host.log` says why. It is tried again after a few seconds, then at longer intervals, or when its files change.
- If its folder is a link to another folder, Remove voice removes the link only and leaves your files alone.

### Speech text tab

<picture>
  <source media="(prefers-color-scheme: light)" srcset="docs/images/speech-text-tab-light.png">
  <img src="docs/images/speech-text-tab.png" alt="The Speech text tab of Kokoro TTS Voice Settings" width="525">
</picture>

These rules change what Kokoro TTS says, never the text a program shows. They are saved in
`%LOCALAPPDATA%\Kokoro TTS\lexicon.json`. Several of them are for English voices only, as noted.

- **Replacements**: words or phrases to say differently. Add... asks for "Instead of" and "Say", for example
  instead of `NVDA` say `N V D A`. Capital letters do not matter. "Whole word only" (ticked at first) matches
  whole words; untick it to match inside longer words too. Edit... and Remove change the selected entry. All
  voices.
- **Replace swear words with**: on at first; words on the list are spoken as "bleep", or as the word you type
  in the box. Edit word list... shows the list, one word per line, with a Restore default list button. The
  built-in list is English and is used with English voices only; a list of your own applies to every voice.
- **Web links** (web and e-mail addresses): "Say the site name" (the default; `https://github.com/hexgrad` is
  spoken "link to github dot com"), "Say 'link'", "Skip links" or "Read in full". Voices of the other languages
  say it in their language ("enlace a github punto com" in Spanish).
- **Normalization bias** (English voices only): which field's acronyms, shorthand and units the voice reads
  the way that field says them. Common (the default) covers everyday and chat shorthand ("btw" is "by the
  way", "FYI" is "F Y I"); Computers, Medical, Engineering, Financial and Military each read the same letters
  their own way ("ER" is "emergency room" under Medical; "CO" is "commanding officer" under Military).
  Common stays active underneath the field you choose. Your own replacements are applied first and win. None
  switches the bias off. The dictionaries are the files in `C:\Program Files\Kokoro TTS\bias`; an update
  replaces them.
- **Help English voices with numbers** (on at first; English voices only): Kokoro's English pronunciation
  reads amounts, years, decimals, ordinals and units well by itself ("$5.20", "1999", "8,000,000", "3rd"), so
  this rule changes only what it gets wrong: phone numbers (groups of digits joined by hyphens, one of them
  four digits or longer: "555-0123" is "five five five-zero one two three") and numbers with a leading zero
  ("007" is "zero zero seven") are read digit by digit, a minus sign is read as "minus" ("-5 degrees"),
  an amount with one decimal as tens of cents ("$1.5" is "one dollar and fifty cents"), and feet and inches as
  two numbers (`5'10"`). A range of years ("1914-1918", "1914-18") or of numbers with a thousands comma
  ("1,000-2,000") is read as two numbers, not as a phone number.
  The other languages' voices read numbers themselves.
- **Shorten runs of symbols to three characters** (on at first; all voices): `Wow!!!!!!!! Really????????` is
  spoken as "Wow!!! Really???", and a line of `--------` or a row of emoji does not drag on.
- **Say a repeated symbol once (two asterisks as one)** (on at first; all voices): `this is **bold** text` is
  "this is asterisk bold asterisk text", `a == b` is "a equals b". Full stops, commas, question and
  exclamation marks, dashes, quotes and brackets keep their repeats, so `Wait...` keeps its pause, and so do
  rating stars, currency signs and the plus signs of `C++`.
- **Shorten runs of the same letter to three** (on at first; all voices): "wwww" is spoken as "www" and
  "soooooo" as "sooo".
- **Skip long words** (on at first; all voices): a word longer than the number in the "longer than" box (20
  characters at first; 10 to 100) is left out, so keyboard mash or a pasted hash is never read out. Long real
  words go too: raise the number or untick the box for languages with long compound words, or add a
  replacement for a word you want to hear.

Two more English-only rules have no box on the tab and are on:

- **Roman numerals**: "World War II" is "World War two", "Henry VIII" is "Henry the eighth", "Chapter IV" is
  "chapter four".
- **Letters of another script**: a run of letters the voice cannot read is named once ("Japanese letters",
  "Cyrillic letters").

To turn either off, close the settings window and put `"roman_numerals": false` or `"foreign_scripts": false`
into `%LOCALAPPDATA%\Kokoro TTS\lexicon.json` (create the file with `{ "roman_numerals": false }` if it is not
there; separate two entries with a comma).

### Below the tabs

- **Text to speak**, **Speak**, **Stop**: speaks the text through Windows speech, as programs will hear it.
  Speak saves the changes on both tabs first. Stop also ends a Test voice from the Voice tab.
- **Use Kokoro TTS as the default Windows voice**: programs that speak with the Windows default voice use
  Kokoro TTS. It applies to your Windows user account.

## Performance

Kokoro has 82 million parameters and runs on the processor. Version 1.1.3, measured with the Heart voice on the
developer's computer (AMD Ryzen 9 9950X3D, 16 cores), with the automatic number of threads:

| | |
|---|---|
| Speed | about 7 times faster than it plays |
| Wait before a 4-word sentence starts | 0.21 seconds |
| Wait before a 31-word sentence starts | 0.21 seconds with Quick start on Balanced, 1.2 seconds with it off |
| Processor use while speaking | 38 % of one core on average, none when silent |
| Memory with the voice loaded | 428 MB |

The time that the program, Windows speech and the sound device add comes on top. A computer with fewer or slower
cores is slower; nothing was measured on one. [benchmark.md](benchmark.md) has the full results, the method and
the comparison with Piper TTS.

The voice host uses up to four processor cores (the performance cores, and never every logical processor, so a
screen reader keeps one) and stays loaded while any program has the voice open and for ten minutes after the
last one closes.

## Uninstall

If a screen reader or another program speaks with Kokoro TTS, switch it to another voice first: a program left
on Kokoro TTS goes silent once the voice is removed.

Open Settings → Apps → Apps & features (on Windows 11: Installed apps), choose Kokoro TTS, then Uninstall.
"Uninstall Kokoro TTS" in the Start menu's Kokoro TTS folder does the same.

This removes the programs, the model, the voices and the voice entry. It keeps your settings and rules
(`HKEY_CURRENT_USER\Software\Kokoro TTS` and the folder `%LOCALAPPDATA%\Kokoro TTS`, which also holds the
logs); delete them yourself for a completely clean removal. If a program still had the voice loaded, Windows
removes the last files at the next restart.

## Troubleshooting

**Kokoro TTS is missing from a program's voice list.**

- Close the program and open it again: many programs read the voice list only when they start.
- Windows Settings' speech page, Edge's Read aloud and other programs that list only Microsoft's newer voices
  do not show SAPI 5 voices.
- 32-bit programs use the 32-bit half of the voice, which is always installed. If such a program still does
  not list it, run the installer again to repair the installation.

**"A file of Kokoro TTS is damaged or missing."** The voice host checks eSpeak NG's data files before it uses
them, because a damaged one could crash it. Windows shows this message once per sign-in, and Kokoro TTS Voice
Settings gives the same reason. Run the installer again to repair the file; your settings are kept. If only one
language's dictionary is damaged, the other languages still speak.

**The first sentence after a break is slow.** The voice host starts when a program first speaks and loads the
325 MB model then; it closes ten minutes after the last program that used it has closed, to free its memory.
The first sentence after that waits while the model loads, about a second on the developer's computer and
longer on a slower one or from a slow disk.

**No sound, or the program reports an error.**

- Open Kokoro TTS Voice Settings. It checks the active voice when it opens and says "Voice ready:" and the
  voice's name, or "The voice could not start:" with the reason. Speak runs the same check before it speaks.
- Look in the logs folder: paste `%LOCALAPPDATA%\Kokoro TTS\logs` into File Explorer's address bar.
  `host.log` comes from the voice host (one line per request, and how it started: the ONNX Runtime version and
  how many threads it chose). `sapi.log` comes from the voice inside the program that speaks and is written
  when something fails. For a line on every request in `sapi.log`, set the DWORD value `Debug` to 1 under
  `HKEY_CURRENT_USER\Software\Kokoro TTS\SAPI`, as below. `sapi.log` then also holds the sentences that the speech
  text rules changed, word for word; without `Debug` neither log holds what was spoken. From a command prompt:

  ```
  reg add "HKCU\Software\Kokoro TTS\SAPI" /v Debug /t REG_DWORD /d 1 /f
  ```

  and set it back to 0 afterwards. Each log is kept under about 1 MB (the previous part is kept as `.1`).

**"Another program answered on the voice pipe."** Kokoro TTS reaches its voice host through a named pipe that
belongs to your Windows account and admits only that account, administrators and the system, and it talks only
to its own `KokoroSapiHost.exe`. This message means another program has taken the pipe's name, and says which.
If that is a `KokoroSapiHost.exe` in another folder, Kokoro TTS was installed there before: close the programs
that were speaking with it and try again after about ten seconds. Otherwise restart Windows.

**The number of processor threads.** `Threads`, a DWORD value under `HKEY_CURRENT_USER\Software\Kokoro
TTS\SAPI` that nothing in Kokoro TTS writes, sets how many threads the voice host uses, 1 to 64; absent or 0
means automatic. It is read when the voice host starts, so close every program that speaks with Kokoro TTS
and wait ten minutes (or restart Windows) after changing it. `host.log` says what the host chose.

**The voice reads numbers digit by digit, says "bleep", says "link to ...", skips repeated punctuation or
leaves out a long word.** These are the rules on the Speech text tab; change or switch them off there.

**The settings window is dark (or light) when you expected the other.** It follows the Windows app mode, and
a High Contrast theme always wins. To force one look, start it from a command prompt with `--theme light` or
`--theme dark`:

```
"C:\Program Files\Kokoro TTS\bin\KokoroVoiceSettings.exe" --theme light
```

**An antivirus program warns about Kokoro TTS.** The programs are not code-signed, so some antivirus products
may flag the installer or `KokoroSapiHost.exe`. If you trust where the installer came from, restore the file
and allow it, and report the false alarm to the antivirus maker.

## Limitations

- Programs see one voice, "Kokoro TTS". Which Kokoro voice speaks is chosen in Kokoro TTS Voice Settings and
  applies to all programs at once. The voice entry tells Windows it is female and speaks English (United
  States) first, then English (United Kingdom), Spanish, French, Italian, Portuguese (Brazil) and Hindi,
  whichever voice is active: a program that picks voices by language or gender sees those fixed values.
- English words spelled the same but said differently (heteronyms such as "read", "live", "record") are told
  apart by simple rules, not by the statistical tagger Kokoro's own Python code uses, so some come out wrong.
  Words missing from the pronunciation lexicons are pronounced by eSpeak NG's rules, which may sound less
  natural.
- The voices of the other languages are fewer and weaker than the English ones: hexgrad grades them C at best
  (B- for the one French voice) or not at all. Their pronunciation comes from eSpeak NG, and the number,
  bias, Roman numeral and foreign-script rules are for English voices only.
- Japanese and Chinese, which Kokoro also speaks, are not included: they need pronunciation tools this version
  does not have.
- No pitch control: Kokoro cannot change pitch, so pitch settings in programs have no effect. In SSML or SAPI
  XML, only changes of speed (rate) and volume, spelled-out text, silences and bookmarks are followed.
- Speed is limited to between 2× slower and 2× faster, whatever the settings window and the program ask for.
- Programs that highlight the word being spoken get estimated word positions, so the highlight can run slightly
  ahead of or behind the voice.
- Quick start can be heard: see Voice tab.
- 64-bit Windows 10 or 11 only, and the programs are not code-signed (see Install).

## Build from source

This part is for developers.

Requirements: 64-bit Windows 10 or 11; Visual Studio 2022 or later with "Desktop development with C++" (the MSVC
x64 and x86 tools, a Windows 10/11 SDK, "C++ CMake tools for Windows", which supply CMake and Ninja, and "C++ ATL",
which the SAPI smoke test needs); Python 3.10 or later; Git; an internet connection for the first fetch (about
400 MB).

Git does not hold the model, its voices or misaki's lexicons: `python build.py fetch` downloads them, at the
revisions and with the SHA-256 hashes pinned in `data/kokoro_downloads.json`, into `downloads\kokoro`.

Clone the repository first:

```
git clone https://github.com/unwarymouse/kokoro-sapi5-edition.git
```

From the repository root, in this order (the elevated steps need a command prompt run as administrator):

1. `python build.py fetch`: the pinned inputs: ONNX Runtime 1.32.0, the eSpeak NG source archive (commit
   212928b), doctest, Inno Setup 6.7.3 (unpacked portably into `tools\innosetup`), the Kokoro model, its 41
   voices, `config.json` and misaki's four English lexicons, each checked against its SHA-256.
2. `python build.py espeak`: unpacks eSpeak NG into `third_party\espeak-ng-src`, applies the source patches of
   `patches\espeak-ng`, builds the static library and `espeak-ng.exe`, then compiles the English dictionary
   again with the dictionary patch of `patches\espeak-ng` applied (no "roman" before a Roman numeral): first
   the unpatched sources, which must give upstream's `en_dict` byte for byte, then the patched ones. The
   result goes to `third_party\espeak-ng`; `build`, `test` and `stage` refuse a tree that does not match the
   pins and patches.
3. `python build.py build`: `build\x64` and `build\x86` with Ninja and MSVC; lays out `build\model` (hard links
   into `downloads\kokoro`) for the tests.
4. `python build.py test`: `tools/gen_roman_lists.py --check`, the unit tests (x64 and x86), the English G2P
   test against the misaki reference (its report goes to `build\x64\tests\g2p_en_test`), `kokoro_test`
   (tokenizer, voices, eSpeak NG, one synthesis per language), the host test, the settings window's
   self-test in the dark and the light theme, which also writes screenshots to `build\screenshots`, and
   `tests\setup_test`: a small setup installs over an engine DLL that programs have loaded.
5. `python build.py stage`: `dist\stage` in the install layout.
6. `python build.py register-dev` (elevated): registers `dist\stage` as the Kokoro TTS voice, for testing
   without the installer. Then `python build.py test --sapi` runs the tests above plus the end-to-end SAPI
   smoke test for x64 and x86 (it speaks aloud on the default audio device). `python build.py unregister-dev`
   (elevated) removes the registration again.
7. `python build.py installer`: two packages, first the source archive `dist\KokoroTTS-Source-<version>.zip`
   (the committed files at `HEAD`; skipped outside a git checkout), then `dist\KokoroTTS-Setup-<version>.exe`,
   which does not hold the source. Release both. Compiling the setup takes a minute or so (LZMA over 393 MB).
8. `powershell -ExecutionPolicy Bypass -File tools\test_installer.ps1` (elevated): silent install, file and
   registry checks in both registry views, speech into WAV files from 64-bit and 32-bit programs (English,
   Spanish and Hindi voices), a repair install while the voice host runs and two programs hold the engine
   DLL, uninstall, and checks that the user's settings and an installed Piper TTS are left alone. It removes a
   dev registration first and puts it back at the end, and puts back the settings it changes.

`python build.py all` runs espeak (when needed), build, test, stage and installer in one go.
`python build.py samples` writes a WAV file per language to `build\samples` through the built host and prints
how long each took. `register-dev` refuses to run while the installed product owns the voice entry, and
`test_installer.ps1` stops when Kokoro TTS is installed (pass `-Force` to install over it and remove it). A
screen reader that speaks through Kokoro TTS keeps the voice's DLL loaded until it exits, whatever voice it is
switched to, so restart it on another voice before the installer test:
`tools\nvda_switch.ps1 -To temp` does that for NVDA without changing its saved settings, and `-To normal` puts
it back. The version number lives in `VERSION`.

Repository layout:

| Folder | Contents |
|---|---|
| `src/common/` | code shared by the engine, the host and the settings window: pipe protocol, settings, voice catalogue, sentence splitting, speech text rules |
| `src/engine/` | `KokoroSapi.dll`, the SAPI 5 engine (x64 and x86) and the Settings... button |
| `src/host/` | `KokoroSapiHost.exe`, the synthesis host: the Kokoro model on ONNX Runtime, the voices, the tokenizer, eSpeak NG, behind a named pipe |
| `src/g2p_en/` | the English pronunciation: a C++ port of misaki's rules over its lexicons |
| `src/settings/` | `KokoroVoiceSettings.exe`, the settings window |
| `tests/` | unit tests (doctest), the G2P parity test, the Kokoro test, the host test, the Speak test, the samples tool, the SAPI smoke test, the update over an engine in use |
| `patches/espeak-ng/` | the source patches and the English dictionary patch applied to eSpeak NG |
| `data/` | `voices.json`: the voice catalogue; `kokoro_downloads.json`: the pinned model files; `bias/`: the Normalization bias dictionaries, installed as they are; `roman/lists.json`: the Roman numeral rule's word lists, compiled into the engine by `tools/gen_roman_lists.py` |
| `installer/` | Inno Setup script (`engine_dll.iss`: the update of an engine DLL in use), the installer's information page, the icon |
| `tools/` | the installer test, the benchmark, `nvda_switch.ps1`, the icon generator, the bias checker, the host log analyser, the generators of the Roman numeral lists, the Kokoro vocabulary and the G2P tables; `fetch` unpacks Inno Setup here |
| `LICENSES/` | licence texts installed with the product, and `README.txt` with the exact versions and hashes of every bundled component |
| `vendor/` | libraries kept in git: doctest, nlohmann/json and miniz (versions and hashes in `vendor/README.md`) |
| `docs/` | SAPI 5 research notes, the screenshots above |
| `downloads/`, `third_party/`, `build/`, `dist/` | made by the build, not in git |

## Licence and credits

Kokoro TTS for Windows is free software under the GNU General Public License v3 (`LICENSE`): it links eSpeak
NG, which is GPL v3. Its source code is distributed beside every installer as a separate download,
`KokoroTTS-Source-<version>.zip`. The `LICENSES` folder in the install folder holds the licences of everything
it includes; its `README.txt` names the exact versions, revisions and SHA-256 hashes of the components and where
their sources are.

It is built on:

- **Kokoro-82M** v1.0 by hexgrad, the model and its voices, Apache License 2.0:
  https://huggingface.co/hexgrad/Kokoro-82M. The model is the fp32 ONNX export published by kokoro-onnx
  (https://github.com/thewh1teagle/kokoro-onnx), the voices come from
  https://huggingface.co/onnx-community/Kokoro-82M-v1.0-ONNX; both unmodified.
- **misaki** 0.9.4 by hexgrad, the English pronunciation lexicons (unmodified) and the rules this project ports
  to C++, Apache License 2.0: https://github.com/hexgrad/misaki
- **eSpeak NG** (pronunciation of the other languages and of English words missing from the lexicons; built
  with this project's small patches in `patches/espeak-ng`), GPL v3: https://github.com/espeak-ng/espeak-ng
- **ONNX Runtime** 1.32.0 by Microsoft, MIT licence: https://github.com/microsoft/onnxruntime
- **nlohmann/json**, MIT licence: https://github.com/nlohmann/json
- **miniz** (unpacks the zips Add voice takes), MIT licence: https://github.com/richgel999/miniz
- **doctest** (tests only, not installed), MIT licence: https://github.com/doctest/doctest
- **Inno Setup** builds the installer: https://jrsoftware.org/isinfo.php

Kokoro's model card says it was trained on permissive and non-copyrighted audio, and that this Creative Commons
Attribution audio was part of the training data of v1.0: Koniwa (https://github.com/koniwa/koniwa), `tnc`,
CC BY 3.0; and SIWIS (https://datashare.ed.ac.uk/handle/10283/2353), CC BY 4.0.
