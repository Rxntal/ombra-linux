// The interface's texts, with Linux's words where the shared sources name Windows. The shared i18n.cpp is
// built under other names here, and its lookups answered after it.
#define Tr   TrShared
#define TrF  TrFShared
#include "ombra/i18n.cpp"
#undef Tr
#undef TrF

#include <string_view>
#include <unordered_map>

namespace ombra {
namespace {

const wchar_t* LinuxWords(const wchar_t* en) {
    static const std::unordered_map<std::wstring_view, const wchar_t*> kWords = {
        {L"Start with Windows", L"Start when you sign in"},
        {L"Auto follows Windows. Applies the next time the overlay opens.", L"Auto follows your system. Applies the next time the overlay opens."},
        {L"Inter and Geist ship with Ombra; System is Windows' own.", L"Inter and Geist ship with Ombra; System is your desktop's own."},
        {L"System: follows Windows' light or dark mode.", L"System: follows your desktop's light or dark mode."},
        {L"System follows Windows' light or dark mode.", L"System follows your desktop's light or dark mode."},
        {L"Smaller clips; Windows needs the HEVC Video Extensions", L"Smaller clips; not every app plays them"},
        {L"Smaller than H.264, needs Windows' HEVC Video Extensions", L"Smaller than H.264; not every app plays it"},
        {L"Show {0} in Explorer", L"Show {0} in your file manager"},
        {L"{0} goes to the Recycle Bin.", L"{0} goes to the trash."},
        {L"The trimmed clip takes the name {0}. The original goes to the Recycle Bin.", L"The trimmed clip takes the name {0}. The original goes to the trash."},
        {L"Replaced the original ({0}); the old one is in the Recycle Bin", L"Replaced the original ({0}); the old one is in the trash"},
        {L"Saved as {0}: the original couldn't go to the Recycle Bin, so it's kept", L"Saved as {0}: the original couldn't go to the trash, so it's kept"},
        {L"Without a shortcut, open it from the tray icon", L"Without a shortcut, open it from your app menu"},
        {L"Not working: Windows refused it. The log has the details.", L"Not working: the desktop refused it, or another app holds it."},
        {L"Automatic, the default, registers each shortcut with Windows and falls back to polling when another app already holds it. Polling reads the "
         L"keys itself; an app sharing a shortcut still reacts to it.",
         L"Shortcuts are registered with Hyprland. On another desktop, set them in its keyboard settings to run the ombra command: \"ombra clip\", "
         L"\"ombra record toggle\", \"ombra-ui --toggle\"."},
        {L"Riot, Steam, Epic, GOG and Ubisoft Connect games are found on their own. Switch one off and it never counts as a game.",
         L"Steam and Heroic games are found on their own. Switch one off and it never counts as a game."},
        {L"No games yet. Riot, Steam, Epic, GOG and Ubisoft Connect games show up here on their own; add any other from ⋯.",
         L"No games yet. Steam and Heroic games show up here on their own; add any other from ⋯."},
        {L"Looks for a new release on GitHub twice a day.", L"Not on Linux yet: new versions are on Ombra's GitHub page."},
        {L"While you're away from the PC and no game is running. Installing restarts Ombra, which empties the replay buffer.", L"Not on Linux yet."},
        {L"This clip is HEVC. Windows plays it with Microsoft's HEVC Video Extensions.", L"This clip is HEVC, and FFmpeg here has no decoder for it."},
        {L"This clip is AV1. Windows plays it with Microsoft's free AV1 Video Extension.", L"This clip is AV1, and FFmpeg here has no decoder for it."},
        {L"It crashed before setup was finished. Send the crash report to the developer? It has the error, your Windows version and GPUs, and a memory "
         L"snapshot that may hold personal details.",
         L"It crashed before setup was finished."},
    };
    const auto it = kWords.find(en);
    return it == kWords.end() ? en : it->second;
}

}  // namespace

const wchar_t* Tr(const wchar_t* en) {
    const wchar_t* t = TrShared(en);
    return t == en && en ? LinuxWords(en) : t;  // a translation keeps its own words
}
std::wstring Tr(const std::wstring& en) { return Tr(en.c_str()); }

}  // namespace ombra
