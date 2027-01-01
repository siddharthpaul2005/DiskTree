#include "disktree/platform/disk_health.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include <nvme.h>
#include <comdef.h>
#include <Wbemidl.h>
#endif

namespace disktree::platform {

namespace {

std::string fmt_bytes(uint64_t b) {
    const char* units[] = {"B", "KB", "MB", "GB", "TB", "PB"};
    double v = double(b);
    int u = 0;
    while (v >= 1024 && u < 5) { v /= 1024; ++u; }
    char buf[32];
    std::snprintf(buf, sizeof buf, v >= 100 ? "%.0f %s" : "%.1f %s", v, units[u]);
    return buf;
}

} // namespace

void judge(DiskHealth& d) {
    d.notes.clear();
    int level = 0; // 0 good, 1 watch, 2 replace
    auto raise = [&](int l, std::string why) { level = std::max(level, l); d.notes.push_back(std::move(why)); };

    if (d.status == "unhealthy") raise(2, "Windows reports this disk as unhealthy. Back up anything important on it now.");
    else if (d.status == "warning") raise(1, "Windows reports a warning for this disk. Back up important files and keep an eye on it.");

    if (d.nvme) {
        const NvmeHealth& n = *d.nvme;
        if (n.warning_bits & 0x08) raise(2, "The drive has switched itself to read-only to protect your data. Copy your files off it.");
        if (n.warning_bits & 0x04) raise(2, "The drive reports its reliability is degraded. Back up and plan to replace it.");
        if (n.warning_bits & 0x01) raise(2, "The drive's spare capacity is below its safe level. Back up and plan to replace it.");
        if (n.warning_bits & 0x02) raise(1, "The drive has reported a temperature warning.");
        if (n.life_used_pct >= 100) raise(2, "The drive has used all of its rated life (" + std::to_string(n.life_used_pct) + "%). It may still work, but replace it soon.");
        else if (n.life_used_pct >= 80) raise(1, "The drive has used " + std::to_string(n.life_used_pct) + "% of its rated life.");
        if (n.spare_threshold && n.spare_pct <= n.spare_threshold + 10 && !(n.warning_bits & 0x01))
            raise(1, "Spare capacity is getting low (" + std::to_string(n.spare_pct) + "%).");
        if (n.media_errors > 0) raise(1, std::to_string(n.media_errors) + " data errors found on the drive's memory. A few can be normal; a rising number isn't.");
        if (n.temperature_c >= 70) raise(1, "It's running hot (" + std::to_string(n.temperature_c) + " °C). Check the laptop's vents or the PC's airflow.");
        if (level == 0)
            d.notes.push_back(std::to_string(100 - std::min<int>(n.life_used_pct, 100)) + "% of rated life left, " +
                              fmt_bytes(n.bytes_written) + " written so far.");
    } else if (level == 0 && d.status == "healthy") {
        d.notes.push_back("Windows reports no problems. Detailed wear and temperature need administrator rights for this drive.");
    }

    if (d.status == "unknown" && !d.nvme) d.verdict = "unknown";
    else d.verdict = level == 2 ? "replace" : level == 1 ? "watch" : "good";
    if (d.verdict == "unknown" && d.notes.empty())
        d.notes.push_back("Windows didn't report this disk's health.");
}

#ifdef _WIN32
namespace {

std::string narrow(const wchar_t* w) {
    if (!w) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(size_t(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && s[i] == ' ') ++i;
    return s.substr(i);
}

std::string bus_name(int t) {
    switch (t) {
        case 17: return "NVMe";
        case 11: return "SATA";
        case 7:  return "USB";
        case 8:  return "RAID";
        case 10: return "SAS";
        case 12: return "SD";
        case 13: return "MMC";
        case 15: return "Virtual";
        case 16: return "Storage Spaces";
        case 3:  return "ATA";
        case 1:  return "SCSI";
        default: return "";
    }
}

// Windows' storage service (Get-PhysicalDisk). Works without administrator rights.
struct WmiDisk { std::string model; int bus = 0; int media = 0; int health = 5; uint64_t size = 0; };

std::map<int, WmiDisk> wmi_disks() {
    std::map<int, WmiDisk> out;
    HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool uninit = SUCCEEDED(init);
    // Ignore RPC_E_TOO_LATE: security was already set for this process
    CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_DEFAULT,
                         RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);
    IWbemLocator* loc = nullptr;
    IWbemServices* svc = nullptr;
    IEnumWbemClassObject* en = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator,
                                   reinterpret_cast<void**>(&loc))) &&
        SUCCEEDED(loc->ConnectServer(_bstr_t(L"ROOT\\Microsoft\\Windows\\Storage"), nullptr, nullptr, nullptr, 0,
                                     nullptr, nullptr, &svc)) &&
        SUCCEEDED(CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL,
                                    RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE)) &&
        SUCCEEDED(svc->ExecQuery(_bstr_t(L"WQL"),
                                 _bstr_t(L"SELECT DeviceId, FriendlyName, BusType, MediaType, HealthStatus, Size FROM MSFT_PhysicalDisk"),
                                 WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &en))) {
        IWbemClassObject* obj = nullptr;
        ULONG got = 0;
        while (en->Next(5000, 1, &obj, &got) == S_OK && got) {
            VARIANT v;
            WmiDisk d;
            int id = -1;
            if (SUCCEEDED(obj->Get(L"DeviceId", 0, &v, nullptr, nullptr)) && v.vt == VT_BSTR) id = _wtoi(v.bstrVal);
            VariantClear(&v);
            if (SUCCEEDED(obj->Get(L"FriendlyName", 0, &v, nullptr, nullptr)) && v.vt == VT_BSTR) d.model = narrow(v.bstrVal);
            VariantClear(&v);
            if (SUCCEEDED(obj->Get(L"BusType", 0, &v, nullptr, nullptr)) && (v.vt == VT_I4 || v.vt == VT_UI2 || v.vt == VT_I2)) d.bus = v.vt == VT_I4 ? v.lVal : v.uiVal;
            VariantClear(&v);
            if (SUCCEEDED(obj->Get(L"MediaType", 0, &v, nullptr, nullptr)) && (v.vt == VT_I4 || v.vt == VT_UI2 || v.vt == VT_I2)) d.media = v.vt == VT_I4 ? v.lVal : v.uiVal;
            VariantClear(&v);
            if (SUCCEEDED(obj->Get(L"HealthStatus", 0, &v, nullptr, nullptr)) && (v.vt == VT_I4 || v.vt == VT_UI2 || v.vt == VT_I2)) d.health = v.vt == VT_I4 ? v.lVal : v.uiVal;
            VariantClear(&v);
            // Size is a uint64, which WMI hands over as a string
            if (SUCCEEDED(obj->Get(L"Size", 0, &v, nullptr, nullptr)) && v.vt == VT_BSTR) d.size = _wcstoui64(v.bstrVal, nullptr, 10);
            VariantClear(&v);
            obj->Release();
            if (id >= 0) out[id] = std::move(d);
        }
    }
    if (en) en->Release();
    if (svc) svc->Release();
    if (loc) loc->Release();
    if (uninit) CoUninitialize();
    return out;
}

HANDLE open_disk(int n) {
    wchar_t path[64];
    swprintf(path, 64, L"\\\\.\\PhysicalDrive%d", n);
    // No access rights needed for the property queries used here
    return CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
}

std::optional<NvmeHealth> nvme_health(HANDLE h) {
    constexpr size_t kLog = sizeof(NVME_HEALTH_INFO_LOG);
    const size_t kOffset = offsetof(STORAGE_PROPERTY_QUERY, AdditionalParameters);
    std::vector<BYTE> buf(kOffset + sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA) + kLog, 0);
    auto* q = reinterpret_cast<STORAGE_PROPERTY_QUERY*>(buf.data());
    auto* p = reinterpret_cast<STORAGE_PROTOCOL_SPECIFIC_DATA*>(q->AdditionalParameters);
    q->PropertyId = StorageDeviceProtocolSpecificProperty;
    q->QueryType = PropertyStandardQuery;
    p->ProtocolType = ProtocolTypeNvme;
    p->DataType = NVMeDataTypeLogPage;
    p->ProtocolDataRequestValue = NVME_LOG_PAGE_HEALTH_INFO;
    p->ProtocolDataRequestSubValue = 0;
    p->ProtocolDataOffset = sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA);
    p->ProtocolDataLength = DWORD(kLog);
    DWORD ret = 0;
    if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, buf.data(), DWORD(buf.size()), buf.data(), DWORD(buf.size()), &ret, nullptr))
        return std::nullopt;
    auto* desc = reinterpret_cast<STORAGE_PROTOCOL_DATA_DESCRIPTOR*>(buf.data());
    auto* data = &desc->ProtocolSpecificData;
    if (data->ProtocolDataOffset < sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA) || data->ProtocolDataLength < kLog) return std::nullopt;
    auto* log = reinterpret_cast<NVME_HEALTH_INFO_LOG*>(reinterpret_cast<BYTE*>(data) + data->ProtocolDataOffset);

    // 128-bit counters: the low 64 bits are plenty
    auto u64 = [](const UCHAR* b) { uint64_t v = 0; std::memcpy(&v, b, 8); return v; };
    NvmeHealth n;
    n.warning_bits = log->CriticalWarning.AsUchar;
    n.critical_warning = n.warning_bits != 0;
    int kelvin = log->Temperature[0] | (log->Temperature[1] << 8);
    n.temperature_c = kelvin ? kelvin - 273 : 0;
    n.spare_pct = log->AvailableSpare;
    n.spare_threshold = log->AvailableSpareThreshold;
    n.life_used_pct = log->PercentageUsed;
    // Data units are thousands of 512-byte blocks
    n.bytes_read = u64(log->DataUnitRead) * 512000ull;
    n.bytes_written = u64(log->DataUnitWritten) * 512000ull;
    n.power_cycles = u64(log->PowerCycle);
    n.power_on_hours = u64(log->PowerOnHours);
    n.unsafe_shutdowns = u64(log->UnsafeShutdowns);
    n.media_errors = u64(log->MediaErrors);
    // A drive that answered with all zeros didn't really answer
    if (!kelvin && !n.power_on_hours && !n.bytes_written && !n.spare_pct) return std::nullopt;
    return n;
}

} // namespace

std::vector<DiskHealth> disk_health() {
    std::vector<DiskHealth> out;
    auto wmi = wmi_disks();

    // Which drive letters live on which physical disk
    std::map<int, std::vector<std::string>> letters;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        wchar_t root[] = {wchar_t(L'A' + i), L':', L'\\', 0};
        UINT type = GetDriveTypeW(root);
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;
        wchar_t vol[] = L"\\\\.\\X:";
        vol[4] = wchar_t(L'A' + i);
        HANDLE h = CreateFileW(vol, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        STORAGE_DEVICE_NUMBER num{};
        DWORD ret = 0;
        if (DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &num, sizeof num, &ret, nullptr))
            letters[int(num.DeviceNumber)].push_back(std::string(1, char('A' + i)) + ":\\");
        CloseHandle(h);
    }

    for (int n = 0; n < 32; ++n) {
        HANDLE h = open_disk(n);
        if (h == INVALID_HANDLE_VALUE) continue;
        DiskHealth d;
        d.number = n;

        // Model and bus from the disk itself, in case the storage service had nothing
        STORAGE_PROPERTY_QUERY q{};
        q.PropertyId = StorageDeviceProperty;
        q.QueryType = PropertyStandardQuery;
        BYTE dbuf[1024] = {};
        DWORD ret = 0;
        int bus = 0;
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, dbuf, sizeof dbuf, &ret, nullptr)) {
            auto* dd = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(dbuf);
            bus = int(dd->BusType);
            std::string vendor = dd->VendorIdOffset && dd->VendorIdOffset < ret ? trim(reinterpret_cast<char*>(dbuf + dd->VendorIdOffset)) : "";
            std::string product = dd->ProductIdOffset && dd->ProductIdOffset < ret ? trim(reinterpret_cast<char*>(dbuf + dd->ProductIdOffset)) : "";
            d.model = trim(vendor.empty() ? product : vendor + " " + product);
        }
        q.PropertyId = StorageDeviceSeekPenaltyProperty;
        DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &seek, sizeof seek, &ret, nullptr))
            d.media = seek.IncursSeekPenalty ? "HDD" : "SSD";
        DISK_GEOMETRY_EX geo{};
        if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &geo, sizeof geo, &ret, nullptr))
            d.size = uint64_t(geo.DiskSize.QuadPart);

        if (auto it = wmi.find(n); it != wmi.end()) {
            const WmiDisk& w = it->second;
            if (!w.model.empty()) d.model = w.model;
            if (w.bus) bus = w.bus;
            if (w.media == 4) d.media = "SSD";
            else if (w.media == 3) d.media = "HDD";
            if (w.size) d.size = w.size;
            d.status = w.health == 0 ? "healthy" : w.health == 1 ? "warning" : w.health == 2 ? "unhealthy" : "unknown";
        } else {
            d.status = "unknown";
        }
        d.bus = bus_name(bus);
        if (bus == 17) d.nvme = nvme_health(h);
        CloseHandle(h);

        if (auto it = letters.find(n); it != letters.end()) d.drives = it->second;
        judge(d);
        out.push_back(std::move(d));
    }
    return out;
}

#else

std::vector<DiskHealth> disk_health() { return {}; }

#endif

} // namespace disktree::platform
