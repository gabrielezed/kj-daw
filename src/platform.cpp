#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <filesystem>
#include <array>

std::filesystem::path chooseFile(void* owner, bool writing, bool wave) {
    std::array<wchar_t,32768> path{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize=sizeof(dialog);
    dialog.hwndOwner=static_cast<HWND>(owner);
    dialog.lpstrFile=path.data();
    dialog.nMaxFile=path.size();
    dialog.lpstrFilter=wave ? L"Stereo wave file\0*.wav\0" : L"KJ session\0*.kj\0";
    dialog.lpstrDefExt=wave ? L"wav" : L"kj";
    dialog.Flags=OFN_EXPLORER|OFN_NOCHANGEDIR|OFN_PATHMUSTEXIST|(writing ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (!(writing ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog))) return {};
    return path.data();
}
bool replaceFile(const std::filesystem::path& temp,const std::filesystem::path& destination) {
    return MoveFileExW(temp.c_str(),destination.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
}
bool mayDiscard(void* owner) {
    return MessageBoxW(static_cast<HWND>(owner),L"Discard unsaved session edits?",L"KJ Studio",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)==IDYES;
}
