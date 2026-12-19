#pragma once
#include <functional>
#include <string>

// eSpeak NG trusts its data files: a damaged one (a bad disk, a copy cut short) makes it read outside its buffers and
// takes the host down. So each is compared with the SHA-256 it had when the host was built before eSpeak NG reads it.
//
// After an update that left the old host in place until a restart the files are sound, but another version's. So
// espeak-ng-data\files.sha256 (written by build.py stage, installed after the files) lists what they were when packed,
// "<sha256>  <path>" on each line, and files that agree with it are accepted too.
namespace kokoro_sapi::host {

// The files every language needs: the phoneme tables, the English dictionary (other languages pass English words to it)
// and the voice files. False with `error` when one is damaged, or one of the first two kinds is missing or unreadable.
bool espeak_core_files_ok(const std::wstring& data_dir, std::string& error);

// The dictionary of `language` ("pt-br": pt_dict), likewise.
bool espeak_dictionary_ok(const std::wstring& data_dir, const std::string& language, std::string& error);

// Called with the path of a damaged or missing file (not of one that another program only holds open), each time one is
// found, on the thread that found it. Set before the first check.
void on_espeak_file_damaged(std::function<void(const std::wstring& path)> handler);

} // namespace kokoro_sapi::host
