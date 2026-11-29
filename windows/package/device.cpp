// Elevated only during setup. Use a fixed instance ID so retries cannot create
// extra microphones. Stage the signed INF before registering a new device.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <newdev.h>
#include <stdio.h>
#include <string>
#include <vector>

namespace {
const GUID mediaClass = {0x4d36e96c, 0xe325, 0x11ce, {0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};
constexpr wchar_t instance[] = L"ROOT\\RADIOMICMIC\\0000";
constexpr wchar_t hardwareIds[] = L"ROOT\\RADIOMICMIC\0"; // REG_MULTI_SZ
constexpr wchar_t infName[] = L"RadioMicMic.inf";

struct Devices {
    HDEVINFO list = SetupDiCreateDeviceInfoList(&mediaClass, nullptr);
    SP_DEVINFO_DATA item = {sizeof(SP_DEVINFO_DATA)};
    ~Devices() { if (list != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(list); }
};

DWORD removeNode(Devices &devices, BOOL &restart) {
    SP_REMOVEDEVICE_PARAMS remove = {};
    remove.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
    remove.ClassInstallHeader.InstallFunction = DIF_REMOVE;
    remove.Scope = DI_REMOVEDEVICE_GLOBAL;
    if (!SetupDiSetClassInstallParamsW(devices.list, &devices.item, &remove.ClassInstallHeader, sizeof(remove)) ||
        !SetupDiCallClassInstaller(DIF_REMOVE, devices.list, &devices.item)) return GetLastError();
    SP_DEVINSTALL_PARAMS_W params = {sizeof(SP_DEVINSTALL_PARAMS_W)};
    restart = !SetupDiGetDeviceInstallParamsW(devices.list, &devices.item, &params)
              || (params.Flags & (DI_NEEDRESTART | DI_NEEDREBOOT));
    return ERROR_SUCCESS;
}

DWORD install(Devices &devices, bool existing, const wchar_t *source, BOOL &restart) {
    wchar_t published[MAX_PATH];
    // SP_COPY_NOOVERWRITE distinguishes a package staged by this attempt.
    const bool staged = SetupCopyOEMInfW(source, nullptr, SPOST_PATH, SP_COPY_NOOVERWRITE,
                                        published, MAX_PATH, nullptr, nullptr) != FALSE;
    if (!staged && GetLastError() != ERROR_FILE_EXISTS) return GetLastError();
    DWORD error = ERROR_SUCCESS;
    bool registered = false;
    if (!existing) {
        if (SetupDiCreateDeviceInfoW(devices.list, instance, &mediaClass, L"RadioMic Microphone",
                                     nullptr, 0, &devices.item) &&
            SetupDiSetDeviceRegistryPropertyW(devices.list, &devices.item, SPDRP_HARDWAREID,
                                              reinterpret_cast<const BYTE *>(hardwareIds), sizeof(hardwareIds)) &&
            SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devices.list, &devices.item)) {
            registered = true;
        } else {
            error = GetLastError();
        }
    }
    if (!error && !UpdateDriverForPlugAndPlayDevicesW(nullptr, hardwareIds, source,
                                                       INSTALLFLAG_FORCE | INSTALLFLAG_NONINTERACTIVE, &restart)) {
        error = GetLastError();
    }
    if (error) {
        if (registered) removeNode(devices, restart);
        if (staged) {
            const wchar_t *name = wcsrchr(published, L'\\');
            SetupUninstallOEMInfW(name ? name + 1 : published, 0, nullptr);
        }
    }
    return error;
}

// Find previous upgrade packages too. Only remove OEM packages whose original
// INF filename and declared provider belong to RadioMic. Never force deletion.
DWORD removePackages() {
    wchar_t windowsDir[MAX_PATH];
    DWORD len = GetWindowsDirectoryW(windowsDir, MAX_PATH);
    if (!len || len >= MAX_PATH) return ERROR_INVALID_NAME;
    std::wstring folder = std::wstring(windowsDir) + L"\\INF\\";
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
        if (owned && !SetupUninstallOEMInfW(item.cFileName, 0, nullptr)) { error = GetLastError(); break; }
    } while (FindNextFileW(search, &item));
    if (!error && GetLastError() != ERROR_NO_MORE_FILES) error = GetLastError();
    FindClose(search);
    return error;
}
}

int wmain(int argc, wchar_t **argv) {
    bool adding = argc == 3 && !_wcsicmp(argv[1], L"install");
    if (!adding && (argc != 2 || _wcsicmp(argv[1], L"remove"))) return ERROR_INVALID_PARAMETER;
    Devices devices;
    if (devices.list == INVALID_HANDLE_VALUE) return (int)GetLastError();
    bool existing = SetupDiOpenDeviceInfoW(devices.list, instance, nullptr, 0, &devices.item) != FALSE;
    if (!existing) {
        DWORD error = GetLastError();
        if (error != ERROR_NO_SUCH_DEVINST && error != ERROR_NOT_FOUND) return (int)error;
    } else {
        wchar_t ids[256] = {};
        DWORD type = 0, bytes = 0;
        if (!SetupDiGetDeviceRegistryPropertyW(devices.list, &devices.item, SPDRP_HARDWAREID, &type,
                                               reinterpret_cast<BYTE *>(ids), sizeof(ids), &bytes)
            || type != REG_MULTI_SZ || bytes != sizeof(hardwareIds)
            || _wcsnicmp(ids, hardwareIds, sizeof(hardwareIds)/sizeof(wchar_t))) return ERROR_INVALID_DATA;
    }
    BOOL restart = FALSE;
    DWORD error = ERROR_SUCCESS;
    if (adding) {
        error = install(devices, existing, argv[2], restart);
    } else {
        if (existing) error = removeNode(devices, restart);
        if (!error) error = removePackages();
    }
    if (error) fwprintf(stderr, L"RadioMic device setup failed (0x%08lX)\n", error);
    return error ? (int)error : restart ? ERROR_SUCCESS_REBOOT_REQUIRED : ERROR_SUCCESS;
}
