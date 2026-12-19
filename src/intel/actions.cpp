#include "disktree/intel/actions.hpp"
#include "disktree/core/snapshot.hpp"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <winioctl.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <functional>
#include <random>
#include <vector>

namespace fs = std::filesystem;

namespace disktree::intel {

namespace {

bool under(std::string_view path, std::string_view base) {
    if (base.empty() || path.size() < base.size()) return false;
    if (path.compare(0, base.size(), base) != 0) return false;
    return path.size() == base.size() || base.back() == '\\' || path[base.size()] == '\\';
}

bool is_drive_root(std::string_view p) { return p.size() == 3 && p[1] == ':' && p[2] == '\\'; }

std::string exe_dir() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
    if (!n) return {};
    auto u8 = fs::path(buf).parent_path().u8string();
    return normalise_scan_path(std::string(reinterpret_cast<const char*>(u8.data()), u8.size()));
#else
    return {};
#endif
}

} // namespace

std::string protected_reason(const std::string& path_in, const platform::KnownDirs& k,
                             bool for_move, bool keep_folder) {
    const std::string p = normalise_scan_path(path_in);
    if (p.empty()) return "No path given.";
    if (is_drive_root(p) || p.size() < 3) return "A whole drive can't be removed or moved.";

    auto n = [](const std::string& s) { return s.empty() ? s : normalise_scan_path(s); };
    // Folders that must stay exactly where they are
    const std::vector<std::string> fixed = {
        n(k.windows), n(k.program_files), n(k.program_files_x86), n(k.program_data),
        n(k.profile), n(k.appdata), n(k.local_appdata), n(k.desktop), n(k.documents),
        n(k.downloads), n(k.pictures), n(k.videos), n(k.music), n(k.temp)};
    for (const auto& f : fixed) {
        if (f.empty()) continue;
        if (p == f && !(keep_folder && !for_move))
            return "This is a Windows or user folder that has to stay where it is.";
        if (p != f && under(f, p))
            return "This folder contains Windows or user folders, so it can't be " +
                   std::string(for_move ? "moved." : "removed.");
    }
    if (!k.windows.empty() && under(p, n(k.windows)))
        return "Files inside Windows are managed by Windows. Use Storage settings instead.";
    for (const auto& pf : {n(k.program_files), n(k.program_files_x86)}) {
        if (pf.empty() || !under(p, pf)) continue;
        if (!for_move) return "Installed programs are removed through Installed apps, not by deleting their files.";
        if (under(p, pf + "\\windowsapps")) return "Microsoft Store apps can't be moved this way. Move them in Installed apps.";
    }
    const std::string name = p.substr(p.find_last_of('\\') + 1);
    if (name == "$recycle.bin" || name == "system volume information")
        return "This folder belongs to Windows.";
    if (p.find("\\$recycle.bin\\") != std::string::npos) return "This is inside the Recycle Bin.";
    for (const auto& own : {exe_dir(), k.local_appdata.empty() ? std::string() : n(k.local_appdata) + "\\disktree"})
        if (!own.empty() && (under(p, own) || under(own, p))) return "This is where DiskTree itself lives.";
    return {};
}

#ifdef _WIN32

namespace {

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// Paths of 240+ characters need the \\?\ form
std::wstring lp(const std::wstring& p) {
    if (p.size() >= 240 && p.rfind(L"\\\\?\\", 0) != 0) return L"\\\\?\\" + p;
    return p;
}

std::wstring strip_slash(std::wstring p) {
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    return p;
}

std::string win_error(DWORD e) {
    switch (e) {
        case ERROR_SHARING_VIOLATION:
        case ERROR_LOCK_VIOLATION:   return "It's in use by another program.";
        case ERROR_ACCESS_DENIED:    return "Windows denied access. It may be in use, or need administrator rights.";
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:   return "It no longer exists.";
        case ERROR_ALREADY_EXISTS:
        case ERROR_FILE_EXISTS:      return "Something with the same name is already there.";
        case ERROR_DISK_FULL:        return "The drive is full.";
        case ERROR_NOT_SAME_DEVICE:  return "It's on a different drive than expected.";
        default:                     return "Windows error " + std::to_string(e) + ".";
    }
}

bool is_link_attr(const WIN32_FIND_DATAW& fd) {
    return (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
           (fd.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT || fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK);
}

bool is_cloud_attr(const WIN32_FIND_DATAW& fd) {
    return (fd.dwFileAttributes & (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN |
                                   FILE_ATTRIBUTE_OFFLINE)) != 0;
}

// Calls f(full_path, find_data) for each entry of a folder
template <typename F>
void each_child(const std::wstring& dir, F&& f) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(lp(dir + L"\\*").c_str(), FindExInfoBasic, &fd,
                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        f(dir + L"\\" + fd.cFileName, fd);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

struct TreeStats { uint64_t bytes = 0, files = 0; bool links = false, cloud = false; };

TreeStats tree_stats(const std::wstring& root) {
    TreeStats s;
    std::vector<std::wstring> stack{root};
    while (!stack.empty()) {
        std::wstring d = std::move(stack.back());
        stack.pop_back();
        each_child(d, [&](const std::wstring& p, const WIN32_FIND_DATAW& fd) {
            if (is_link_attr(fd)) { s.links = true; return; }
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { stack.push_back(p); return; }
            if (is_cloud_attr(fd)) s.cloud = true;
            s.bytes += (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            s.files += 1;
        });
    }
    return s;
}

uint64_t file_size(const std::wstring& p) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(lp(p).c_str(), GetFileExInfoStandard, &a)) return 0;
    return (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
}

std::wstring volume_of(const std::wstring& p) {
    wchar_t vol[MAX_PATH + 1] = {};
    if (!GetVolumePathNameW(lp(p).c_str(), vol, MAX_PATH)) return {};
    std::wstring v = vol;
    if (v.rfind(L"\\\\?\\", 0) == 0) v = v.substr(4);
    return v;   // "C:\"
}

const std::wstring& user_sid() {
    static const std::wstring sid = widen(platform::current_user_sid());
    return sid;
}

std::wstring random_suffix() {
    static thread_local std::mt19937 rng{std::random_device{}()};
    static const wchar_t* chars = L"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    std::uniform_int_distribution<int> pick(0, 35);
    std::wstring s(6, L'A');
    for (auto& c : s) c = chars[pick(rng)];
    return s;
}

// Reads the original path out of a $I record
std::wstring read_i_record(const std::wstring& i_path) {
    HANDLE h = CreateFileW(lp(i_path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::vector<char> buf(65536 * 2 + 64);
    DWORD got = 0;
    ReadFile(h, buf.data(), DWORD(buf.size()), &got, nullptr);
    CloseHandle(h);
    if (got < 28) return {};
    int64_t version = 0;
    std::memcpy(&version, buf.data(), 8);
    if (version == 2) {
        uint32_t len = 0;
        std::memcpy(&len, buf.data() + 24, 4);
        if (28 + size_t(len) * 2 > got) return {};
        std::wstring s(reinterpret_cast<const wchar_t*>(buf.data() + 28), len);
        while (!s.empty() && s.back() == L'\0') s.pop_back();
        return s;
    }
    if (version == 1 && got >= 24 + 520) {   // Windows Vista-8: fixed 260 characters
        std::wstring s(reinterpret_cast<const wchar_t*>(buf.data() + 24), 260);
        s.resize(wcsnlen(s.c_str(), s.size()));
        return s;
    }
    return {};
}

// The current user's Recycle Bin folder on the drive holding `item`.
// Windows creates it the first time something on that drive is deleted;
// if it doesn't exist yet, recycle a throw-away file through the shell so
// Windows makes it with the right permissions.
std::wstring bin_folder(const std::wstring& item, std::string& err) {
    std::wstring vol = volume_of(item);
    if (vol.empty() || user_sid().empty()) { err = "Can't find this drive's Recycle Bin."; return {}; }
    if (GetDriveTypeW(vol.c_str()) != DRIVE_FIXED) {
        err = "Only drives inside this PC have a Recycle Bin. Delete files on removable drives yourself.";
        return {};
    }
    std::wstring bin = vol + L"$Recycle.Bin\\" + user_sid();
    if (GetFileAttributesW(bin.c_str()) != INVALID_FILE_ATTRIBUTES) return bin;

    std::wstring parent = fs::path(item).parent_path().wstring();
    std::wstring seed = parent + L"\\.disktree-seed-" + random_suffix() + L".tmp";
    HANDLE h = CreateFileW(lp(seed).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        std::wstring from = seed + L'\0';
        SHFILEOPSTRUCTW op{};
        op.wFunc  = FO_DELETE;
        op.pFrom  = from.c_str();
        op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
        SHFileOperationW(&op);
        DeleteFileW(lp(seed).c_str());
    }
    if (GetFileAttributesW(bin.c_str()) == INVALID_FILE_ATTRIBUTES) {
        err = "This drive has no Recycle Bin.";
        return {};
    }
    // Remove the seed's own entry again
    each_child(bin, [&](const std::wstring& p, const WIN32_FIND_DATAW& fd) {
        if (wcsncmp(fd.cFileName, L"$I", 2) != 0) return;
        if (read_i_record(p) != seed) return;
        std::wstring r = bin + L"\\$R" + (fd.cFileName + 2);
        DeleteFileW(lp(r).c_str());
        DeleteFileW(lp(p).c_str());
    });
    return bin;
}

// Renames one item into the bin and writes its $I record. 0 or a Win32 error.
DWORD recycle_one(const std::wstring& item, uint64_t size, bool is_dir, const std::wstring& bin,
                  std::vector<BinEntry>& out) {
    std::wstring name = fs::path(item).filename().wstring();
    std::wstring ext  = is_dir ? L"" : fs::path(item).extension().wstring();
    if (ext.size() > 16) ext.clear();
    std::wstring r, i;
    for (int tries = 0; tries < 20; ++tries) {
        std::wstring sfx = random_suffix() + ext;
        r = bin + L"\\$R" + sfx;
        i = bin + L"\\$I" + sfx;
        if (GetFileAttributesW(r.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(i.c_str()) == INVALID_FILE_ATTRIBUTES)
            break;
    }
    if (!MoveFileExW(lp(item).c_str(), lp(r).c_str(), 0)) return GetLastError();

    // $I record, version 2: version, size, deletion time, path length, path
    std::vector<char> rec;
    auto put = [&](const void* p, size_t n) { rec.insert(rec.end(), (const char*)p, (const char*)p + n); };
    int64_t version = 2, sz = int64_t(size);
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    uint32_t len = uint32_t(item.size() + 1);
    put(&version, 8); put(&sz, 8); put(&now, 8); put(&len, 4);
    put(item.c_str(), (item.size() + 1) * sizeof(wchar_t));

    HANDLE h = CreateFileW(lp(i).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD wrote = 0;
    bool ok = h != INVALID_HANDLE_VALUE &&
              WriteFile(h, rec.data(), DWORD(rec.size()), &wrote, nullptr) && wrote == rec.size();
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!ok) {
        DWORD e = GetLastError();
        DeleteFileW(lp(i).c_str());
        MoveFileExW(lp(r).c_str(), lp(item).c_str(), 0);   // put it back
        return e ? e : ERROR_WRITE_FAULT;
    }
    out.push_back({narrow(item), narrow(r), narrow(i), size, is_dir});
    return 0;
}

bool dir_empty(const std::wstring& d) {
    bool any = false;
    each_child(d, [&](const std::wstring&, const WIN32_FIND_DATAW&) { any = true; });
    return !any;
}

// ── Junctions ──

struct MountPointBuffer {
    DWORD ReparseTag;
    WORD  ReparseDataLength;
    WORD  Reserved;
    WORD  SubstituteNameOffset;
    WORD  SubstituteNameLength;
    WORD  PrintNameOffset;
    WORD  PrintNameLength;
    WCHAR PathBuffer[1];
};

bool make_junction(const std::wstring& link, const std::wstring& target, DWORD& err) {
    if (!CreateDirectoryW(lp(link).c_str(), nullptr)) { err = GetLastError(); return false; }
    HANDLE h = CreateFileW(lp(link).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = GetLastError(); RemoveDirectoryW(lp(link).c_str()); return false; }
    std::wstring sub = L"\\??\\" + target, print = target;
    size_t path_bytes = (sub.size() + 1 + print.size() + 1) * sizeof(wchar_t);
    size_t total = offsetof(MountPointBuffer, PathBuffer) + path_bytes;
    std::vector<char> buf(total, 0);
    auto* b = reinterpret_cast<MountPointBuffer*>(buf.data());
    b->ReparseTag           = IO_REPARSE_TAG_MOUNT_POINT;
    b->ReparseDataLength    = WORD(total - 8);
    b->SubstituteNameOffset = 0;
    b->SubstituteNameLength = WORD(sub.size() * sizeof(wchar_t));
    b->PrintNameOffset      = WORD((sub.size() + 1) * sizeof(wchar_t));
    b->PrintNameLength      = WORD(print.size() * sizeof(wchar_t));
    std::memcpy(b->PathBuffer, sub.c_str(), (sub.size() + 1) * sizeof(wchar_t));
    std::memcpy(reinterpret_cast<char*>(b->PathBuffer) + b->PrintNameOffset, print.c_str(),
                (print.size() + 1) * sizeof(wchar_t));
    DWORD ret = 0;
    BOOL ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buf.data(), DWORD(total), nullptr, 0, &ret, nullptr);
    if (!ok) err = GetLastError();
    CloseHandle(h);
    if (!ok) RemoveDirectoryW(lp(link).c_str());
    return ok;
}

std::wstring junction_target(const std::wstring& link) {
    HANDLE h = CreateFileW(lp(link).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::vector<char> buf(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    DWORD got = 0;
    BOOL ok = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, nullptr, 0, buf.data(), DWORD(buf.size()), &got, nullptr);
    CloseHandle(h);
    if (!ok) return {};
    auto* b = reinterpret_cast<MountPointBuffer*>(buf.data());
    if (b->ReparseTag != IO_REPARSE_TAG_MOUNT_POINT) return {};
    std::wstring sub(b->PathBuffer + b->SubstituteNameOffset / 2, b->SubstituteNameLength / 2);
    if (sub.rfind(L"\\??\\", 0) == 0) sub = sub.substr(4);
    return sub;
}

std::string copy_tree(const std::wstring& src, const std::wstring& dst, std::atomic<uint64_t>* done,
                      const std::atomic<bool>* cancel) {
    if (!CreateDirectoryExW(lp(src).c_str(), lp(dst).c_str(), nullptr))
        return "Couldn't create " + narrow(dst) + ": " + win_error(GetLastError());
    std::vector<std::pair<std::wstring, std::wstring>> stack{{src, dst}};
    std::string err;
    while (!stack.empty() && err.empty()) {
        auto [s, d] = std::move(stack.back());
        stack.pop_back();
        each_child(s, [&](const std::wstring& p, const WIN32_FIND_DATAW& fd) {
            if (!err.empty()) return;
            if (cancel && *cancel) { err = "Cancelled."; return; }
            std::wstring to = d + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!CreateDirectoryExW(lp(p).c_str(), lp(to).c_str(), nullptr))
                    err = "Couldn't create " + narrow(to) + ": " + win_error(GetLastError());
                else
                    stack.push_back({p, to});
                return;
            }
            if (!CopyFileExW(lp(p).c_str(), lp(to).c_str(), nullptr, nullptr, nullptr, COPY_FILE_FAIL_IF_EXISTS))
                err = "Couldn't copy " + narrow(p) + ": " + win_error(GetLastError());
            else if (done)
                *done += (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        });
    }
    return err;
}

} // namespace

RecycleOutcome recycle(const std::string& path, bool keep_folder, std::atomic<uint64_t>* done,
                       const std::atomic<bool>* cancel) {
    RecycleOutcome out;
    std::wstring w = strip_slash(widen(path));
    DWORD attrs = GetFileAttributesW(lp(w).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) { out.error = "It no longer exists."; return out; }
    std::string err;
    std::wstring bin = bin_folder(w, err);
    if (bin.empty()) { out.error = err; return out; }

    DWORD last_error = 0;
    std::function<void(const std::wstring&, bool)> go = [&](const std::wstring& p, bool keep) {
        if (cancel && *cancel) return;
        DWORD a = GetFileAttributesW(lp(p).c_str());
        if (a == INVALID_FILE_ATTRIBUTES) return;
        bool dir  = a & FILE_ATTRIBUTE_DIRECTORY;
        bool link = a & FILE_ATTRIBUTE_REPARSE_POINT;
        if (!keep) {
            uint64_t sz = dir ? (link ? 0 : tree_stats(p).bytes) : file_size(p);
            DWORD e = recycle_one(p, sz, dir, bin, out.entries);
            if (e == 0) {
                out.bytes += sz;
                if (done) *done += sz;
                return;
            }
            last_error = e;
            if (!dir || link) { out.skipped += 1; return; }
        }
        // A folder with something in use inside: take everything else
        each_child(p, [&](const std::wstring& c, const WIN32_FIND_DATAW&) { go(c, false); });
        if (!keep && dir_empty(p)) {
            if (recycle_one(p, 0, true, bin, out.entries) != 0) out.skipped += 1;
        }
    };
    go(w, keep_folder);

    if (out.entries.empty() && out.skipped)
        out.error = "Nothing could be moved: " + win_error(last_error) +
                    " Close the programs using it and try again.";
    return out;
}

std::string restore(const BinEntry& e) {
    std::wstring r = widen(e.r_path), i = widen(e.i_path), orig = widen(e.original);
    if (GetFileAttributesW(lp(r).c_str()) == INVALID_FILE_ATTRIBUTES)
        return "It's no longer in the Recycle Bin.";
    if (GetFileAttributesW(lp(orig).c_str()) != INVALID_FILE_ATTRIBUTES)
        return "Something with the same name is already at " + e.original + ".";
    std::error_code ec;
    fs::create_directories(fs::path(orig).parent_path(), ec);
    if (!MoveFileExW(lp(r).c_str(), lp(orig).c_str(), 0)) return win_error(GetLastError());
    DeleteFileW(lp(i).c_str());
    return {};
}

std::string empty_recycle_bin(const std::string& drive_root) {
    std::wstring root = widen(drive_root);
    HRESULT hr = SHEmptyRecycleBinW(nullptr, root.c_str(),
                                    SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
    if (SUCCEEDED(hr) || hr == E_UNEXPECTED) return {};   // E_UNEXPECTED: it was already empty
    return "Windows couldn't empty the Recycle Bin (error " + std::to_string(uint32_t(hr)) + ").";
}

MovePlan plan_move(const std::string& src, const std::string& dest_parent, const platform::KnownDirs& dirs) {
    MovePlan plan;
    std::wstring s = strip_slash(widen(src)), dp = strip_slash(widen(dest_parent));
    plan.src  = narrow(s);
    plan.dest = narrow(dp + (dp.ends_with(L"\\") ? L"" : L"\\") + fs::path(s).filename().wstring());

    if (auto why = protected_reason(src, dirs, true); !why.empty()) plan.problems.push_back(why);
    DWORD a = GetFileAttributesW(lp(s).c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) {
        plan.problems.push_back("The folder no longer exists.");
        return plan;
    }
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) {
        plan.problems.push_back("This folder is already a link to somewhere else.");
        return plan;
    }
    DWORD da = GetFileAttributesW(lp(dp).c_str());
    if (da == INVALID_FILE_ATTRIBUTES || !(da & FILE_ATTRIBUTE_DIRECTORY)) {
        plan.problems.push_back("The destination folder doesn't exist.");
        return plan;
    }
    std::wstring sv = volume_of(s), dv = volume_of(dp);
    if (!sv.empty() && _wcsicmp(sv.c_str(), dv.c_str()) == 0)
        plan.problems.push_back("Pick a folder on a different drive. Moving within one drive frees no space.");
    if (GetDriveTypeW(dv.c_str()) != DRIVE_FIXED)
        plan.problems.push_back("Pick a drive inside this PC. If a removable drive is unplugged, the moved folder disappears.");
    if (GetFileAttributesW(lp(widen(plan.dest)).c_str()) != INVALID_FILE_ATTRIBUTES)
        plan.problems.push_back("There is already a folder called \"" + narrow(fs::path(s).filename().wstring()) +
                                "\" there.");

    TreeStats st = tree_stats(s);
    plan.bytes = st.bytes;
    plan.files = st.files;
    if (st.links) plan.problems.push_back("The folder contains links to other places, which can't be moved safely.");
    if (st.cloud) plan.problems.push_back("The folder contains online-only (cloud) files. Move it with OneDrive instead.");

    ULARGE_INTEGER avail{}, total{}, freeb{};
    if (GetDiskFreeSpaceExW(dp.c_str(), &avail, &total, &freeb)) plan.dest_free = avail.QuadPart;
    if (plan.dest_free < plan.bytes + plan.bytes / 50 + (256ull << 20))
        plan.problems.push_back("There isn't enough free space on the destination drive.");
    return plan;
}

MoveOutcome move_with_link(const MovePlan& plan, std::atomic<uint64_t>* done, const std::atomic<bool>* cancel) {
    MoveOutcome out;
    if (!plan.problems.empty()) { out.error = plan.problems.front(); return out; }
    std::wstring src = widen(plan.src), dest = widen(plan.dest);

    // 1. copy, then check the copy is complete
    std::string err = copy_tree(src, dest, done, cancel);
    if (err.empty()) {
        TreeStats got = tree_stats(dest);
        if (got.bytes != plan.bytes || got.files != plan.files)
            err = "The copy doesn't match the original (files changed while copying). Nothing was moved.";
    }
    if (!err.empty()) {
        std::error_code ec;
        fs::remove_all(fs::path(dest), ec);
        out.error = err;
        return out;
    }
    // 2. step the original aside; fails cleanly if a program has it open
    std::wstring aside = src + L".disktree-moving-" + random_suffix();
    if (!MoveFileExW(lp(src).c_str(), lp(aside).c_str(), 0)) {
        DWORD e = GetLastError();
        std::error_code ec;
        fs::remove_all(fs::path(dest), ec);
        out.error = "The folder is in use (" + win_error(e) + ") Close the programs using it and try again.";
        return out;
    }
    // 3. the link that keeps the old path working
    DWORD jerr = 0;
    if (!make_junction(src, dest, jerr)) {
        MoveFileExW(lp(aside).c_str(), lp(src).c_str(), 0);
        std::error_code ec;
        fs::remove_all(fs::path(dest), ec);
        out.error = "Couldn't create the link: " + win_error(jerr) + " Nothing was moved.";
        return out;
    }
    // 4. the old copy goes for good: the data is safe on the other drive
    std::error_code ec;
    fs::remove_all(fs::path(aside), ec);
    if (ec || GetFileAttributesW(lp(aside).c_str()) != INVALID_FILE_ATTRIBUTES) out.leftover = narrow(aside);
    return out;
}

std::string undo_move(const std::string& src_u8, const std::string& dest_u8, std::atomic<uint64_t>* done) {
    std::wstring src = widen(src_u8), dest = widen(dest_u8);
    if (!is_link_to(src_u8, dest_u8))
        return "The link at " + src_u8 + " is gone or points somewhere else, so it can't be undone automatically.";
    if (GetFileAttributesW(lp(dest).c_str()) == INVALID_FILE_ATTRIBUTES)
        return "The moved folder at " + dest_u8 + " no longer exists.";
    std::wstring back = src + L".disktree-restoring";
    std::string err = copy_tree(dest, back, done, nullptr);
    if (!err.empty()) {
        std::error_code ec;
        fs::remove_all(fs::path(back), ec);
        return err;
    }
    if (!RemoveDirectoryW(lp(src).c_str())) {   // removes only the link
        DWORD e = GetLastError();
        std::error_code ec;
        fs::remove_all(fs::path(back), ec);
        return "Couldn't remove the link: " + win_error(e);
    }
    if (!MoveFileExW(lp(back).c_str(), lp(src).c_str(), 0)) {
        DWORD e = GetLastError();
        DWORD jerr = 0;
        make_junction(src, dest, jerr);   // keep things working
        return "Couldn't put the folder back: " + win_error(e);
    }
    std::error_code ec;
    fs::remove_all(fs::path(dest), ec);
    return {};
}

bool is_link_to(const std::string& link, const std::string& target) {
    std::wstring t = junction_target(widen(link));
    if (t.empty()) return false;
    return normalise_scan_path(narrow(t)) == normalise_scan_path(target);
}

#else   // ── not Windows ─────────────────────────────────────────

RecycleOutcome recycle(const std::string&, bool, std::atomic<uint64_t>*, const std::atomic<bool>*) {
    RecycleOutcome o;
    o.error = "Recycling is only supported on Windows.";
    return o;
}
std::string restore(const BinEntry&) { return "Only supported on Windows."; }
std::string empty_recycle_bin(const std::string&) { return "Only supported on Windows."; }
MovePlan plan_move(const std::string& src, const std::string& dest_parent, const platform::KnownDirs&) {
    MovePlan p;
    p.src = src;
    p.dest = dest_parent;
    p.problems.push_back("Moving folders is only supported on Windows.");
    return p;
}
MoveOutcome move_with_link(const MovePlan&, std::atomic<uint64_t>*, const std::atomic<bool>*) {
    return {"Only supported on Windows.", ""};
}
std::string undo_move(const std::string&, const std::string&, std::atomic<uint64_t>*) {
    return "Only supported on Windows.";
}
bool is_link_to(const std::string&, const std::string&) { return false; }

#endif

} // namespace disktree::intel
