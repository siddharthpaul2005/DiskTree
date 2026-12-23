#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace disktree::platform {

// A program listed under "Installed apps" (the registry's Uninstall keys).
struct InstalledApp {
    std::string name;        // DisplayName
    std::string publisher;   // may be empty
    std::string location;    // install folder; may be empty when the installer didn't record it
};

// Every installed program for this machine and the current user, de-duplicated
// by name. Empty on non-Windows platforms.
std::vector<InstalledApp> installed_apps();

// Well-known folders the classifier's rules refer to. Any of them can be
// empty when the platform has no such folder.
struct KnownDirs {
    std::string windows;            // C:\Windows
    std::string program_files;      // C:\Program Files
    std::string program_files_x86;  // C:\Program Files (x86)
    std::string program_data;       // C:\ProgramData
    std::string profile;            // C:\Users\me
    std::string appdata;            // C:\Users\me\AppData\Roaming
    std::string local_appdata;      // C:\Users\me\AppData\Local
    std::string temp;               // %TEMP%, long form
    std::string desktop, documents, downloads, pictures, videos, music;
};
KnownDirs known_dirs();

// The current user's security id as a string ("S-1-5-21-..."), which names
// the user's folder inside each drive's $Recycle.Bin. Empty if unknown.
std::string current_user_sid();

} // namespace disktree::platform
