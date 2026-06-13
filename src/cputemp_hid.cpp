// cputemp-hid - Linux driver for a water-cooler pump-head LCD that enumerates
// as a USB HID "gaming keyboard" (1A2C:4984). Equivalent of the vendor's
// Windows-only "CPU TEMP Monitor" tool.
//
// The device is a standard USB HID, driven via HID feature reports - no kernel
// driver needed. This program depends only on libc/libstdc++ and Linux headers.
//
// Two-row display: top = temperature (C/F), bottom = CPU load% or power(W).
// 64-byte feature report, report ID 0x07:
//   [0]=0x07  [1..3]=temperature digits  [4]=flags  [5..7]=bottom-row digits  [8..63]=0
//   flags: bit0=Fahrenheit, bit4=bottom row is load% (clear = power W)
// Digits are raw 0-9 values (hundreds, tens, ones), not ASCII.

#include <linux/hidraw.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <getopt.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using std::optional;
using std::string;
using std::vector;

static constexpr uint16_t VID = 0x1A2C;
static constexpr uint16_t PID = 0x4984;
static constexpr uint8_t  REPORT_ID = 0x07;
static constexpr size_t   REPORT_LEN = 64;   // full report length, including the report-ID byte

// --- small file/string helpers -------------------------------------------
static string trim(const string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static optional<string> read_text(const fs::path& p) {
    std::ifstream f(p);
    if (!f) return std::nullopt;
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static optional<long> read_long(const fs::path& p) {
    auto t = read_text(p);
    if (!t) return std::nullopt;
    try { return std::stol(trim(*t)); } catch (...) { return std::nullopt; }
}

static vector<uint8_t> read_bytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return vector<uint8_t>(std::istreambuf_iterator<char>(f),
                           std::istreambuf_iterator<char>());
}

static string to_hex(const uint8_t* d, size_t n) {
    string out;
    char b[4];
    for (size_t i = 0; i < n; ++i) {
        std::snprintf(b, sizeof b, "%02X", d[i]);
        if (i) out += ' ';
        out += b;
    }
    return out;
}

// --- device discovery -----------------------------------------------------
// Scan /sys/class/hidraw, match VID/PID, prefer the interface whose report
// descriptor declares report ID 0x07.
struct HidDev {
    string path;             // /dev/hidrawN
    string hid_id;           // 0003:00001A2C:00004984
    bool has_id7 = false;
    vector<uint8_t> desc;
};

static vector<HidDev> find_devices() {
    vector<HidDev> out;
    std::error_code ec;
    fs::path base = "/sys/class/hidraw";
    if (!fs::exists(base, ec)) return out;
    for (const auto& e : fs::directory_iterator(base, ec)) {
        string name = e.path().filename().string();         // hidrawN
        fs::path devdir = e.path() / "device";
        auto uevent = read_text(devdir / "uevent");
        if (!uevent) continue;

        string hid_id;
        std::istringstream iss(*uevent);
        for (string line; std::getline(iss, line);) {
            if (line.rfind("HID_ID=", 0) == 0) { hid_id = trim(line.substr(7)); break; }
        }
        if (hid_id.empty()) continue;

        unsigned bus = 0, vid = 0, pid = 0;
        if (std::sscanf(hid_id.c_str(), "%x:%x:%x", &bus, &vid, &pid) != 3) continue;
        if ((vid & 0xFFFF) != VID || (pid & 0xFFFF) != PID) continue;

        HidDev d;
        d.path = "/dev/" + name;
        d.hid_id = hid_id;
        d.desc = read_bytes(devdir / "report_descriptor");
        for (size_t i = 0; i + 1 < d.desc.size(); ++i)    // report ID 0x07 == bytes 0x85 0x07
            if (d.desc[i] == 0x85 && d.desc[i + 1] == 0x07) { d.has_id7 = true; break; }
        out.push_back(std::move(d));
    }
    std::sort(out.begin(), out.end(), [](const HidDev& a, const HidDev& b) {
        if (a.has_id7 != b.has_id7) return a.has_id7;       // report-ID-0x07 interface first
        return a.path < b.path;
    });
    return out;
}

// --- sensors --------------------------------------------------------------
static optional<double> read_cpu_temp_c() {
    optional<double> best;
    int best_score = -1;
    std::error_code ec;
    fs::path base = "/sys/class/hwmon";
    if (!fs::exists(base, ec)) return std::nullopt;

    for (const auto& hw : fs::directory_iterator(base, ec)) {
        auto nameOpt = read_text(hw.path() / "name");
        string nm = nameOpt ? trim(*nameOpt) : "";
        int score = 0;
        if (nm == "coretemp" || nm == "k10temp" || nm == "zenpower") score = 3;
        else if (nm == "cpu_thermal" || nm == "k8temp")              score = 2;
        else if (nm == "acpitz")                                     score = 1;
        if (score == 0) continue;

        vector<fs::path> inputs;
        for (const auto& f : fs::directory_iterator(hw.path(), ec)) {
            string fn = f.path().filename().string();
            if (fn.rfind("temp", 0) == 0 && fn.size() > 6 &&
                fn.compare(fn.size() - 6, 6, "_input") == 0)
                inputs.push_back(f.path());
        }
        if (inputs.empty()) continue;
        std::sort(inputs.begin(), inputs.end());

        fs::path chosen;
        for (const auto& ip : inputs) {                     // prefer Package / Tctl / Tdie / Composite
            string label_path = ip.string();
            label_path.resize(label_path.size() - 6);       // strip "_input"
            auto lab = read_text(label_path + "_label");
            string label = lab ? trim(*lab) : "";
            if (label.find("Package") != string::npos || label.find("Tctl") != string::npos ||
                label.find("Tdie") != string::npos || label.find("Composite") != string::npos) {
                chosen = ip; break;
            }
        }
        if (chosen.empty()) {                               // else take the hottest channel
            long mx = LONG_MIN;
            for (const auto& ip : inputs) {
                auto v = read_long(ip);
                if (v && *v > mx) { mx = *v; chosen = ip; }
            }
        }
        auto val = read_long(chosen);
        if (val && score > best_score) { best_score = score; best = *val / 1000.0; }
    }
    return best;
}

static double read_cpu_usage_pct(double sample_window = 0.3) {
    static bool have = false;
    static long pt = 0, pi = 0;
    auto snap = [](long& total, long& idle) {
        std::ifstream f("/proc/stat");
        string cpu;
        f >> cpu;                                           // "cpu"
        string rest;
        std::getline(f, rest);
        std::istringstream iss(rest);
        vector<long> v;
        for (long x; iss >> x;) v.push_back(x);
        idle = (v.size() > 3 ? v[3] : 0) + (v.size() > 4 ? v[4] : 0);  // idle + iowait
        total = 0;
        for (long x : v) total += x;
    };
    long t, i;
    snap(t, i);
    if (!have) {                                            // first call: sample twice
        std::this_thread::sleep_for(std::chrono::duration<double>(sample_window));
        pt = t; pi = i; have = true;
        snap(t, i);
    }
    long dt = t - pt, di = i - pi;
    pt = t; pi = i;
    if (dt <= 0) return 0.0;
    return std::clamp(100.0 * (dt - di) / dt, 0.0, 100.0);
}

static vector<std::pair<fs::path, fs::path>> rapl_packages() {
    vector<std::pair<fs::path, fs::path>> out;
    std::error_code ec;
    fs::path base = "/sys/class/powercap";
    if (!fs::exists(base, ec)) return out;
    for (const auto& e : fs::directory_iterator(base, ec)) {
        string n = e.path().filename().string();
        if (n.rfind("intel-rapl:", 0) == 0 &&
            std::count(n.begin(), n.end(), ':') == 1) {     // top-level package domain, not :N:M
            fs::path ej = e.path() / "energy_uj";
            if (fs::exists(ej, ec)) out.push_back({ej, e.path() / "max_energy_range_uj"});
        }
    }
    return out;
}

static optional<double> read_cpu_power_w(double sample_window = 0.3) {
    auto pkgs = rapl_packages();
    if (pkgs.empty()) return std::nullopt;
    static bool have = false;
    static long pe = 0;
    static auto pts = std::chrono::steady_clock::now();
    auto total = [&]() {
        long s = 0;
        for (auto& p : pkgs) { auto v = read_long(p.first); if (v) s += *v; }
        return s;
    };
    long e = total();
    auto now = std::chrono::steady_clock::now();
    if (!have) {
        std::this_thread::sleep_for(std::chrono::duration<double>(sample_window));
        pe = e; pts = now; have = true;
        e = total(); now = std::chrono::steady_clock::now();
    }
    long de = e - pe;
    double dt = std::chrono::duration<double>(now - pts).count();
    pe = e; pts = now;
    if (de < 0) {                                           // counter wraparound
        long range = 0;
        for (auto& p : pkgs) { auto v = read_long(p.second); if (v) range += *v; }
        de += range;
    }
    if (dt <= 0) return 0.0;
    return std::max(0.0, de / 1e6 / dt);
}

// --- report ---------------------------------------------------------------
static vector<uint8_t> build_report(optional<double> temp_c, double second,
                                     bool fahrenheit, bool usage_mode) {
    vector<uint8_t> buf(REPORT_LEN, 0);
    buf[0] = REPORT_ID;
    auto put3 = [&](long v, int idx) {
        v = std::clamp<long>(v, 0, 999);
        buf[idx]     = (v / 100) % 10;
        buf[idx + 1] = (v / 10) % 10;
        buf[idx + 2] = v % 10;
    };
    // Top row. Like the original, a non-positive raw reading (no sensor) shows
    // 0 rather than the Fahrenheit-converted 32.
    if (!temp_c || *temp_c <= 0) {
        buf[1] = buf[2] = buf[3] = 0;
    } else {
        double t = fahrenheit ? *temp_c * 1.8 + 32 : *temp_c;
        put3(std::lround(t), 1);
    }
    uint8_t flags = 0;
    if (fahrenheit) flags |= 0x01;                          // bit0: Fahrenheit
    if (usage_mode) flags |= 0x10;                          // bit4: bottom row is load% (clear = W)
    buf[4] = flags;
    put3(std::lround(second), 5);                           // bottom row
    return buf;
}

static int send_feature(int fd, const vector<uint8_t>& buf) {
    return ioctl(fd, HIDIOCSFEATURE(buf.size()), buf.data());
}

// --- subcommands / main ---------------------------------------------------
static void cmd_list() {
    auto devs = find_devices();
    if (devs.empty()) {
        std::printf("no hidraw node matching %04X:%04X\n", VID, PID);
        return;
    }
    for (const auto& d : devs)
        std::printf("%s  HID_ID=%s  descriptor=%zuB%s\n", d.path.c_str(), d.hid_id.c_str(),
                    d.desc.size(), d.has_id7 ? "  <- has report ID 0x07 (recommended)" : "");
}

static string pick_device(const string& explicit_path) {
    if (!explicit_path.empty()) return explicit_path;
    auto devs = find_devices();
    if (devs.empty()) {
        std::fprintf(stderr, "device %04X:%04X not found; check it is plugged in and run as root\n",
                     VID, PID);
        std::exit(1);
    }
    if (!devs.front().has_id7)
        std::fprintf(stderr, "warning: %s does not declare report ID 0x07; may be the wrong "
                             "interface (try --list / --device)\n", devs.front().path.c_str());
    return devs.front().path;
}

static void cmd_descriptor(const string& dev_path) {
    vector<uint8_t> desc;
    for (const auto& d : find_devices())
        if (d.path == dev_path) { desc = d.desc; break; }
    std::printf("# %s report descriptor (%zu bytes):\n", dev_path.c_str(), desc.size());
    for (size_t i = 0; i < desc.size(); i += 16)
        std::printf("  %s\n", to_hex(desc.data() + i, std::min<size_t>(16, desc.size() - i)).c_str());
}

static void usage() {
    std::printf(
        "usage: cputemp-hid [options]\n"
        "  (no options)     keep pushing CPU temperature + load to the display\n"
        "  --list           list matching hidraw nodes\n"
        "  --descriptor     dump the selected node's report descriptor\n"
        "  --once           send a single frame and exit\n"
        "  --raw \"07 FD 00\"  send an arbitrary feature report (protocol poking)\n"
        "  --device PATH    use a specific /dev/hidrawN\n"
        "  --interval SEC   refresh interval in seconds (default 1)\n"
        "  --fahrenheit     show the top row in Fahrenheit\n"
        "  --power          bottom row shows package power W (Intel RAPL) instead of load%%\n"
        "  --help           this help\n");
}

int main(int argc, char** argv) {
    string dev_arg, raw_arg;
    bool opt_list = false, opt_desc = false, opt_once = false;
    bool fahrenheit = false, power = false;
    double interval = 1.0;

    static const option longopts[] = {
        {"device", required_argument, nullptr, 'd'},
        {"list", no_argument, nullptr, 'l'},
        {"descriptor", no_argument, nullptr, 'D'},
        {"once", no_argument, nullptr, 'o'},
        {"raw", required_argument, nullptr, 'r'},
        {"interval", required_argument, nullptr, 'i'},
        {"fahrenheit", no_argument, nullptr, 'f'},
        {"power", no_argument, nullptr, 'p'},
        {"help", no_argument, nullptr, 'h'},
        {nullptr, 0, nullptr, 0}};
    for (int c; (c = getopt_long(argc, argv, "d:lDor:i:fph", longopts, nullptr)) != -1;) {
        switch (c) {
            case 'd': dev_arg = optarg; break;
            case 'l': opt_list = true; break;
            case 'D': opt_desc = true; break;
            case 'o': opt_once = true; break;
            case 'r': raw_arg = optarg; break;
            case 'i': interval = std::atof(optarg); break;
            case 'f': fahrenheit = true; break;
            case 'p': power = true; break;
            case 'h': usage(); return 0;
            default: usage(); return 2;
        }
    }

    if (opt_list) { cmd_list(); return 0; }

    string dev_path = pick_device(dev_arg);

    if (opt_desc) { cmd_descriptor(dev_path); return 0; }

    int fd = ::open(dev_path.c_str(), O_RDWR);
    if (fd < 0) {
        std::fprintf(stderr, "open %s failed: %s (need root, or install the udev rule)\n",
                     dev_path.c_str(), std::strerror(errno));
        return 1;
    }

    int rc = 0;
    if (!raw_arg.empty()) {                                  // send an arbitrary frame
        vector<uint8_t> data;
        std::istringstream iss(raw_arg);
        for (string tok; iss >> tok;) data.push_back((uint8_t)std::strtol(tok.c_str(), nullptr, 16));
        if (data.size() < REPORT_LEN) data.resize(REPORT_LEN, 0);
        if (send_feature(fd, data) < 0) {
            std::fprintf(stderr, "send failed: %s\n", std::strerror(errno));
            rc = 1;
        } else {
            std::printf("sent [%s]: %s\n", dev_path.c_str(), to_hex(data.data(), 8).c_str());
        }
        ::close(fd);
        return rc;
    }

    bool usage_mode = !power;
    const char* unit_t = fahrenheit ? "F" : "C";
    const char* unit_s = usage_mode ? "%" : "W";
    bool warned_t = false, warned_p = false;

    auto push_once = [&](double& out_temp, double& out_second, vector<uint8_t>& out_buf) -> bool {
        auto temp = read_cpu_temp_c();
        if (!temp && !warned_t) {
            std::fprintf(stderr, "cannot read CPU temperature (hwmon); install lm-sensors "
                                 "or check /sys/class/hwmon\n");
            warned_t = true;
        }
        double second;
        if (usage_mode) {
            second = read_cpu_usage_pct();
        } else {
            auto p = read_cpu_power_w();
            if (!p && !warned_p) {
                std::fprintf(stderr, "cannot read RAPL power (/sys/class/powercap/intel-rapl:*)\n");
                warned_p = true;
            }
            second = p.value_or(0.0);
        }
        out_temp = temp.value_or(0.0);
        out_second = second;
        out_buf = build_report(temp, second, fahrenheit, usage_mode);
        return send_feature(fd, out_buf) >= 0;
    };

    if (opt_once) {
        double t, s; vector<uint8_t> buf;
        bool ok = push_once(t, s, buf);
        std::printf("CPU %.1f%s  %s %.0f%s  ->  %s\n", t, unit_t,
                    usage_mode ? "load" : "power", s, unit_s, to_hex(buf.data(), 8).c_str());
        ::close(fd);
        return ok ? 0 : 1;
    }

    std::printf("pushing to %s (Ctrl-C to stop)\n", dev_path.c_str());
    for (;;) {
        double t, s; vector<uint8_t> buf;
        if (!push_once(t, s, buf)) {
            std::fprintf(stderr, "\nsend error: %s (device unplugged?)\n", std::strerror(errno));
            rc = 1;
            break;
        }
        std::printf("\rCPU %5.1f%s   %s %3.0f%s   ", t, unit_t,
                    usage_mode ? "load" : "power", s, unit_s);
        std::fflush(stdout);
        std::this_thread::sleep_for(std::chrono::duration<double>(interval));
    }
    ::close(fd);
    return rc;
}
