// Linked into every test program. Several suites use the program's own identity
// ("AiCore/AiAssistant"), so without this file a test run changes the settings of
// the person who runs it. The redirection starts before main() and lasts for the
// whole process; a test program that cannot be isolated does not start.

#include <cstdio>
#include <cstdlib>

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>

namespace
{

class PrivateUserRegistry
{
public:
    PrivateUserRegistry()
    {
        wchar_t temp[MAX_PATH + 1] = {};
        const DWORD length = GetTempPathW(MAX_PATH + 1, temp);
        LSTATUS status = length == 0 || length > MAX_PATH ? ERROR_PATH_NOT_FOUND : ERROR_SUCCESS;
        if (status == ERROR_SUCCESS) {
            removeLeftovers(temp);
            mFile = std::wstring(temp) + L"aicore-test-settings-" + std::to_wstring(GetCurrentProcessId()) + L"-"
                + std::to_wstring(GetTickCount64()) + L".dat";
            status = RegLoadAppKeyW(mFile.c_str(), &mRoot, KEY_ALL_ACCESS, 0, 0);
        }
        if (status == ERROR_SUCCESS) {
            status = RegOverridePredefKey(HKEY_CURRENT_USER, mRoot);
        }
        if (status != ERROR_SUCCESS) {
            std::fprintf(stderr, "Test settings could not be separated from the user's settings (error %ld).\n", long(status));
            std::fflush(stderr);
            std::_Exit(3);
        }
    }

    ~PrivateUserRegistry()
    {
        RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        RegCloseKey(mRoot);
        for (const wchar_t* suffix : {L"", L".LOG1", L".LOG2"}) {
            DeleteFileW((mFile + suffix).c_str());
        }
    }

    PrivateUserRegistry(const PrivateUserRegistry&) = delete;
    PrivateUserRegistry& operator=(const PrivateUserRegistry&) = delete;

private:
    // Windows may still hold the file when a test program ends; the next one removes it.
    // Files of programs that are running now are locked and stay.
    static void removeLeftovers(const std::wstring& folder)
    {
        WIN32_FIND_DATAW found;
        const HANDLE search = FindFirstFileW((folder + L"aicore-test-settings-*.dat*").c_str(), &found);
        if (search == INVALID_HANDLE_VALUE) {
            return;
        }
        do {
            DeleteFileW((folder + found.cFileName).c_str());
        } while (FindNextFileW(search, &found));
        FindClose(search);
    }

    HKEY mRoot = nullptr;
    std::wstring mFile;
};

const PrivateUserRegistry kPrivateUserRegistry;

} // namespace

#else

#include <filesystem>
#include <string>
#include <unistd.h>

namespace
{

class PrivateConfigFolder
{
public:
    PrivateConfigFolder()
    {
        // A runner that already chose a folder keeps it.
        const char* chosen = std::getenv("XDG_CONFIG_HOME");
        if (chosen && *chosen) {
            return;
        }
        std::error_code error;
        std::string pattern = (std::filesystem::temp_directory_path(error) / "aicore-test-settings-XXXXXX").string();
        if (error || !mkdtemp(pattern.data()) || setenv("XDG_CONFIG_HOME", pattern.c_str(), 1) != 0) {
            std::fprintf(stderr, "Test settings could not be separated from the user's settings.\n");
            std::_Exit(3);
        }
        mFolder = pattern;
    }

    ~PrivateConfigFolder()
    {
        if (!mFolder.empty()) {
            std::error_code ignored;
            std::filesystem::remove_all(mFolder, ignored);
        }
    }

    PrivateConfigFolder(const PrivateConfigFolder&) = delete;
    PrivateConfigFolder& operator=(const PrivateConfigFolder&) = delete;

private:
    std::string mFolder;
};

const PrivateConfigFolder kPrivateConfigFolder;

} // namespace

#endif
