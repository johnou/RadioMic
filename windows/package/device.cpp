// Run elevated from Setup. Bind only the RadioMic-owned PnP instance.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <newdev.h>
#include <initguid.h>
#include <devpkey.h>
#include <stdio.h>
#include <string>
#include <vector>

namespace {
const GUID mediaClass = {0x4d36e96c, 0xe325, 0x11ce, {0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};
constexpr wchar_t instance[] = L"ROOT\\RADIOMICMIC\\0000";
constexpr wchar_t hardwareIds[] = L"ROOT\\RADIOMICMIC\0"; // REG_MULTI_SZ
constexpr wchar_t infName[] = L"RadioMicMic.inf";
constexpr wchar_t settingsKey[] = L"SOFTWARE\\RadioMic\\Installer";
constexpr wchar_t journalValue[] = L"PendingDeviceSetup";
constexpr wchar_t removalValue[] = L"PendingDeviceRemoval";

struct Devices {
    HDEVINFO list = SetupDiCreateDeviceInfoList(&mediaClass, nullptr);
    SP_DEVINFO_DATA item = {sizeof(SP_DEVINFO_DATA)};
    ~Devices() { if (list != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(list); }
};

// A failed or interrupted setup restores this state before reusing the device.
struct Journal {
    DWORD version = 1;
    BOOL hadDevice = FALSE;
    BOOL needsRestart = FALSE;
    wchar_t previousDriver[MAX_PATH] = {};
    wchar_t stagedDriver[MAX_PATH] = {};
};

DWORD openDevice(Devices &devices, bool &exists) {
    if (devices.list == INVALID_HANDLE_VALUE) return GetLastError();

    exists = SetupDiOpenDeviceInfoW(devices.list, instance, nullptr, 0, &devices.item) != FALSE;
    if (!exists) {
        DWORD error = GetLastError();
        return error == ERROR_NO_SUCH_DEVINST || error == ERROR_NOT_FOUND ? ERROR_SUCCESS : error;
    }

    wchar_t ids[256] = {};
    DWORD type = 0, bytes = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(devices.list, &devices.item, SPDRP_HARDWAREID, &type,
                                           reinterpret_cast<BYTE *>(ids), sizeof(ids), &bytes))
        return GetLastError();
    if (type != REG_MULTI_SZ || bytes != sizeof(hardwareIds) ||
        _wcsnicmp(ids, hardwareIds, sizeof(hardwareIds) / sizeof(wchar_t)))
        return ERROR_INVALID_DATA;
    return ERROR_SUCCESS;
}

DWORD registerDevice(Devices &devices) {
    if (!SetupDiCreateDeviceInfoW(devices.list, instance, &mediaClass, L"RadioMic Microphone",
                                  nullptr, 0, &devices.item) ||
        !SetupDiSetDeviceRegistryPropertyW(devices.list, &devices.item, SPDRP_HARDWAREID,
                                           reinterpret_cast<const BYTE *>(hardwareIds), sizeof(hardwareIds)) ||
        !SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devices.list, &devices.item))
        return GetLastError();
    return ERROR_SUCCESS;
}

DWORD readBoundDriver(Devices &devices, wchar_t (&name)[MAX_PATH]) {
    DEVPROPTYPE type = 0;
    if (!SetupDiGetDevicePropertyW(devices.list, &devices.item, &DEVPKEY_Device_DriverInfPath, &type,
                                   reinterpret_cast<BYTE *>(name), sizeof(name), nullptr, 0)) {
        DWORD error = GetLastError();
        name[0] = L'\0';
        return error == ERROR_NOT_FOUND ? ERROR_SUCCESS : error;
    }
    return type == DEVPROP_TYPE_STRING && name[MAX_PATH - 1] == L'\0'
        ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}

DWORD bindDriver(Devices &devices, const wchar_t *inf, BOOL &restart) {
    if (!*inf) {
        return DiInstallDevice(nullptr, devices.list, &devices.item, nullptr,
                               DIIDFLAG_INSTALLNULLDRIVER, &restart) ? ERROR_SUCCESS : GetLastError();
    }

    SP_DEVINSTALL_PARAMS_W parameters = {sizeof(SP_DEVINSTALL_PARAMS_W)};
    if (!SetupDiGetDeviceInstallParamsW(devices.list, &devices.item, &parameters))
        return GetLastError();
    parameters.Flags |= DI_ENUMSINGLEINF | DI_QUIETINSTALL;
    parameters.FlagsEx |= DI_FLAGSEX_ALLOWEXCLUDEDDRVS;
    if (wcslen(inf) >= MAX_PATH) return ERROR_FILENAME_EXCED_RANGE;
    wcscpy(parameters.DriverPath, inf);
    if (!SetupDiSetDeviceInstallParamsW(devices.list, &devices.item, &parameters) ||
        !SetupDiBuildDriverInfoList(devices.list, &devices.item, SPDIT_COMPATDRIVER))
        return GetLastError();

    SP_DRVINFO_DATA_W driver = {sizeof(SP_DRVINFO_DATA_W)};
    DWORD error = ERROR_SUCCESS;
    if (!SetupDiEnumDriverInfoW(devices.list, &devices.item, SPDIT_COMPATDRIVER, 0, &driver) ||
        !DiInstallDevice(nullptr, devices.list, &devices.item, &driver, 0, &restart))
        error = GetLastError();
    SetupDiDestroyDriverInfoList(devices.list, &devices.item, SPDIT_COMPATDRIVER);
    return error;
}

bool missing(DWORD error) {
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

std::wstring infFolder() {
    wchar_t windowsDirectory[MAX_PATH];
    DWORD length = GetWindowsDirectoryW(windowsDirectory, MAX_PATH);
    return length && length < MAX_PATH
        ? std::wstring(windowsDirectory) + L"\\INF\\" : std::wstring();
}

DWORD readJournal(Journal &journal, bool &exists) {
    DWORD size = sizeof(journal);
    DWORD error = RegGetValueW(HKEY_LOCAL_MACHINE, settingsKey, journalValue, RRF_RT_REG_BINARY,
                               nullptr, &journal, &size);
    exists = error == ERROR_SUCCESS;
    if (missing(error)) return ERROR_SUCCESS;
    if (error) return error;
    if (size != sizeof(journal) || journal.version != Journal{}.version ||
        journal.previousDriver[MAX_PATH - 1] || journal.stagedDriver[MAX_PATH - 1] ||
        wcspbrk(journal.previousDriver, L"\\/:") || wcspbrk(journal.stagedDriver, L"\\/:"))
        return ERROR_INVALID_DATA;
    return ERROR_SUCCESS;
}

DWORD saveState(const wchar_t *name, DWORD type, const void *data, DWORD size) {
    HKEY key;
    DWORD error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, settingsKey, 0, nullptr, REG_OPTION_NON_VOLATILE,
                                  KEY_SET_VALUE, nullptr, &key, nullptr);
    if (error) return error;
    error = RegSetValueExW(key, name, 0, type, static_cast<const BYTE *>(data), size);
    RegCloseKey(key);
    return error;
}

DWORD saveJournal(const Journal &journal) {
    return saveState(journalValue, REG_BINARY, &journal, sizeof(journal));
}

DWORD clearJournal() {
    DWORD error = RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, settingsKey, journalValue);
    return missing(error) ? ERROR_SUCCESS : error;
}

DWORD deletePackage(const wchar_t *name) {
    if (!*name || SetupUninstallOEMInfW(name, 0, nullptr)) return ERROR_SUCCESS;
    DWORD error = GetLastError();
    return missing(error) ? ERROR_SUCCESS : error;
}

DWORD removeNode(Devices &devices, BOOL &restart) {
    return DiUninstallDevice(nullptr, devices.list, &devices.item, 0, &restart)
        ? ERROR_SUCCESS : GetLastError();
}

DWORD rollback() {
    Journal journal;
    bool pending;
    DWORD error = readJournal(journal, pending);
    if (error || !pending) return error;

    Devices devices;
    bool exists;
    error = openDevice(devices, exists);
    if (error) return error;
    BOOL restart = FALSE;
    if (journal.hadDevice) {
        if (!exists) {
            error = registerDevice(devices);
            if (error) return error;
        }
        wchar_t current[MAX_PATH] = {};
        error = readBoundDriver(devices, current);
        if (!error && _wcsicmp(current, journal.previousDriver)) {
            if (*journal.previousDriver) {
                std::wstring folder = infFolder();
                if (folder.empty()) return ERROR_INVALID_NAME;
                std::wstring previous = folder + journal.previousDriver;
                error = bindDriver(devices, previous.c_str(), restart);
            } else {
                error = bindDriver(devices, L"", restart);
            }
        }
    } else if (exists) {
        error = removeNode(devices, restart);
    }
    if (error) return error;
    if (restart && !journal.needsRestart) {
        journal.needsRestart = TRUE;
        error = saveJournal(journal);
        if (error) return error;
    }
    error = deletePackage(journal.stagedDriver);
    if (journal.needsRestart && error == ERROR_INF_IN_USE_BY_DEVICES) return ERROR_FAIL_REBOOT_REQUIRED;
    if (error) return error;
    error = clearJournal();
    if (error) return error;
    return restart ? ERROR_FAIL_REBOOT_REQUIRED : ERROR_SUCCESS;
}

DWORD prepare(const wchar_t *source, BOOL &restart) {
    DWORD error = rollback();
    if (error) return error;

    Devices devices;
    bool exists;
    error = openDevice(devices, exists);
    if (error) return error;
    Journal journal;
    journal.hadDevice = exists;
    if (exists) {
        error = readBoundDriver(devices, journal.previousDriver);
        if (error) return error;
    }

    wchar_t published[MAX_PATH] = {};
    const bool staged = SetupCopyOEMInfW(source, nullptr, SPOST_PATH, SP_COPY_NOOVERWRITE,
                                         published, MAX_PATH, nullptr, nullptr) != FALSE;
    if (!staged) {
        error = GetLastError();
        if (error != ERROR_FILE_EXISTS) return error;
    }
    const wchar_t *basename = wcsrchr(published, L'\\');
    if (!basename || !basename[1]) return ERROR_INVALID_NAME;
    if (staged) wcscpy(journal.stagedDriver, basename + 1);
    error = saveJournal(journal);
    if (error) {
        DWORD cleanup = deletePackage(journal.stagedDriver);
        if (cleanup) fwprintf(stderr, L"Could not undo driver staging (0x%08lX)\n", cleanup);
        return error;
    }

    if (!exists) error = registerDevice(devices);
    if (!error) error = bindDriver(devices, published, restart);
    if (error) {
        DWORD cleanup = rollback();
        if (cleanup) fwprintf(stderr, L"Driver rollback needs attention (0x%08lX)\n", cleanup);
        if (cleanup == ERROR_FAIL_REBOOT_REQUIRED) return cleanup;
    }
    return error;
}

// Find previous upgrade packages too. Only remove OEM packages whose original
// INF filename and declared provider belong to RadioMic. Never force deletion.
DWORD removePackages() {
    std::wstring folder = infFolder();
    if (folder.empty()) return ERROR_INVALID_NAME;
    WIN32_FIND_DATAW item;
    HANDLE search = FindFirstFileW((folder + L"oem*.inf").c_str(), &item);
    if (search == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : error;
    }
    DWORD error = ERROR_SUCCESS;
    do {
        const std::wstring path = folder + item.cFileName;
        DWORD bytes = 0;
        SetupGetInfInformationW(path.c_str(), INFINFO_INF_NAME_IS_ABSOLUTE, nullptr, 0, &bytes);
        if (bytes < sizeof(SP_INF_INFORMATION)) continue;
        std::vector<BYTE> buffer(bytes);
        auto info = reinterpret_cast<SP_INF_INFORMATION *>(buffer.data());
        SP_ORIGINAL_FILE_INFO_W original = {sizeof(SP_ORIGINAL_FILE_INFO_W)};
        if (!SetupGetInfInformationW(path.c_str(), INFINFO_INF_NAME_IS_ABSOLUTE, info, bytes, nullptr) ||
            !SetupQueryInfOriginalFileInformationW(info, 0, nullptr, &original) ||
            _wcsicmp(original.OriginalInfName, infName)) continue;
        HINF file = SetupOpenInfFileW(path.c_str(), L"MEDIA", INF_STYLE_WIN4, nullptr);
        if (file == INVALID_HANDLE_VALUE) { error = GetLastError(); break; }
        INFCONTEXT line;
        wchar_t provider[64];
        bool owned = SetupFindFirstLineW(file, L"Version", L"Provider", &line) &&
                     SetupGetStringFieldW(&line, 1, provider, 64, nullptr) &&
                     !_wcsicmp(provider, L"RadioMic");
        SetupCloseInfFile(file);
        if (owned) {
            error = deletePackage(item.cFileName);
            if (error) break;
        }
    } while (FindNextFileW(search, &item));
    if (!error && GetLastError() != ERROR_NO_MORE_FILES) error = GetLastError();
    FindClose(search);
    return error;
}

DWORD remove(BOOL &restart) {
    Devices devices;
    bool exists;
    DWORD error = openDevice(devices, exists);
    if (error) return error;
    if (exists) {
        error = removeNode(devices, restart);
        if (error) return error;
        if (restart) {
            DWORD pending = 1;
            error = saveState(removalValue, REG_DWORD, &pending, sizeof(pending));
            if (error) return error;
        }
    }
    error = removePackages();
    if (error == ERROR_INF_IN_USE_BY_DEVICES) {
        DWORD pending = 0;
        DWORD size = sizeof(pending);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, settingsKey, removalValue, RRF_RT_REG_DWORD,
                         nullptr, &pending, &size) == ERROR_SUCCESS && pending)
            return ERROR_FAIL_REBOOT_REQUIRED;
    }
    if (error) return error;

    error = RegDeleteTreeW(HKEY_LOCAL_MACHINE, settingsKey);
    return missing(error) ? ERROR_SUCCESS : error;
}
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) return ERROR_INVALID_PARAMETER;
    SetupSetNonInteractiveMode(TRUE);

    BOOL restart = FALSE;
    DWORD error;
    if (argc == 3 && !_wcsicmp(argv[1], L"prepare")) {
        error = prepare(argv[2], restart);
    } else if (argc == 2 && !_wcsicmp(argv[1], L"rollback")) {
        error = rollback();
    } else if (argc == 2 && !_wcsicmp(argv[1], L"commit")) {
        error = clearJournal();
    } else if (argc == 2 && !_wcsicmp(argv[1], L"remove")) {
        error = remove(restart);
    } else {
        return ERROR_INVALID_PARAMETER;
    }

    if (error) fwprintf(stderr, L"RadioMic device setup failed (0x%08lX)\n", error);
    return error ? (int)error : restart ? ERROR_SUCCESS_REBOOT_REQUIRED : ERROR_SUCCESS;
}
