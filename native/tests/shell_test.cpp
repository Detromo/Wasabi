// run.ps1: slow links shell commands
// "Open with" and "Add to Wasabi": what register_files writes and unregister_files removes. Usage as the other tests.
// Everything goes into a new key under HKCU\Software that only this run uses, and is removed at the end. The real
// registration (no root) is never called.
#include "../src/shell.h"
#include "check.h"

using namespace check;

static const Str PREFIX = L"Software\\WasabiTest-";
static const wchar_t* const TYPES[] = {L".wav", L".mp3", L".flac", L".ogg", L".m4a", L".aac", L".wma", L".aif", L".aiff", L".opus", L".cue"};

// The value, or "<none>"; a value without data, as OpenWithProgids has, reads as "".
static Str value(const Str& key, const wchar_t* name = L"") {
    wchar_t text[1024] = {};
    DWORD size = sizeof text - 2;
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_ANY, nullptr, text, &size)) return L"<none>";
    return text;
}

static bool key_there(const Str& key) {
    HKEY open;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_READ, &open)) return false;
    RegCloseKey(open);
    return true;
}

static void set(const Str& key, const wchar_t* name, const Str& text) {
    CHECK(!RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_SZ, text.c_str(), DWORD(text.size() + 1) * 2),
          "the test to be able to write its own registry value");
}

static void remove_test_key(const Str& root) {
    RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, root.c_str());
    CHECK(!key_there(root), "the test registry key to be gone at the end");
}

static void written_and_removed(const Str& root) {
    const Str exe = L"C:\\Some Folder\\Wasabi.exe", classes = root + L"\\Classes\\";
    CHECK(register_files(exe, root.c_str()), "registering to succeed");
    CHECK(value(classes + L"Workstation.Wasabi.Audio\\shell\\open\\command") == L"\"" + exe + L"\" \"%1\"", "Open with to run the program with the file");
    CHECK(value(classes + L"Applications\\Wasabi.exe\\shell\\open\\command") == L"\"" + exe + L"\" \"%1\"", "the same under Applications");
    Str able = root + L"\\Workstation\\Wasabi\\Capabilities";
    CHECK(value(root + L"\\RegisteredApplications", L"Workstation.Wasabi") == able, "an entry for Default apps");
    for (const wchar_t* type : TYPES) {
        Str verb = classes + L"SystemFileAssociations\\" + type + L"\\shell\\Wasabi.Add";
        CHECK(value(verb) == L"Add to Wasabi", "Add to Wasabi for each file type");
        CHECK(value(verb + L"\\command") == L"\"" + exe + L"\" --add \"%1\"", "Add to Wasabi to add, not play");
        CHECK(value(classes + type + L"\\OpenWithProgids", L"Workstation.Wasabi.Audio") == L"", "Wasabi offered under Open with");
        CHECK(value(able + L"\\FileAssociations", type) == L"Workstation.Wasabi.Audio", "the type listed for Default apps");
        CHECK(value(classes + type) == L"<none>", "no default program to be taken over");
    }

    const Str moved = L"D:\\Elsewhere\\Wasabi.exe";
    CHECK(register_files(moved, root.c_str()), "registering again to succeed");
    CHECK(value(classes + L"Applications\\Wasabi.exe\\shell\\open\\command") == L"\"" + moved + L"\" \"%1\"", "the new place to replace the old");

    CHECK(unregister_files(root.c_str()), "unregistering to succeed");
    CHECK(!key_there(root), "nothing to be left, not even empty keys");
    CHECK(unregister_files(root.c_str()), "unregistering twice to be harmless");
}

static void others_left_alone(const Str& root) {
    const Str classes = root + L"\\Classes\\", other = L"\"C:\\Other\\Wasabi.exe\" \"%1\"";
    const Str shared = classes + L"Applications\\Wasabi.exe\\shell\\open\\command";
    set(shared, L"", other);  // another program that happens to have the same file name
    set(classes + L".mp3\\OpenWithProgids", L"Other.Player", L"");
    set(root + L"\\RegisteredApplications", L"Other.Player", L"Somewhere");
    CHECK(register_files(L"C:\\Ours\\Wasabi.exe", root.c_str()), "registering beside others to succeed");
    CHECK(value(shared) == other, "the other program's command to stay");
    CHECK(value(classes + L"Workstation.Wasabi.Audio\\shell\\open\\command") == L"\"C:\\Ours\\Wasabi.exe\" \"%1\"", "our own entry all the same");
    CHECK(unregister_files(root.c_str()), "unregistering beside others to succeed");
    CHECK(value(shared) == other, "the other program's command still there");
    CHECK(value(classes + L".mp3\\OpenWithProgids", L"Other.Player") == L"", "the other Open with entry still there");
    CHECK(value(root + L"\\RegisteredApplications", L"Other.Player") == L"Somewhere", "the other Default apps entry still there");
    CHECK(value(classes + L".mp3\\OpenWithProgids", L"Workstation.Wasabi.Audio") == L"<none>", "our Open with entry removed");
    CHECK(!key_there(classes + L"Workstation.Wasabi.Audio") && !key_there(root + L"\\Workstation"), "our own keys removed");
}

int wmain(int argc, wchar_t** argv) {
    start(argc, argv);
    const Str root = PREFIX + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    // An empty root, or the default one, would be the real registration
    if (root.compare(0, PREFIX.size(), PREFIX) || root.size() <= PREFIX.size() || key_there(root)) {
        printf("Refusing to run: no unused test registry key\n");
        return 2;
    }
    const Str real = L"Software\\Workstation\\Wasabi";
    const Str real_exe = value(real, L"Exe"), real_created = value(real, L"Created");

    CHECK(!register_files(L"C:\\x\\Wasabi.exe", L""), "an empty root to be refused");
    CHECK(!unregister_files(L""), "an empty root to be refused");
    CHECK(!register_files(L"", root.c_str()) && !key_there(root), "no program path: nothing written");
    written_and_removed(root);
    remove_test_key(root);
    others_left_alone(root);
    remove_test_key(root);

    CHECK(value(real, L"Exe") == real_exe && value(real, L"Created") == real_created, "the real registration to be untouched");
    return finish("shell_test");
}
