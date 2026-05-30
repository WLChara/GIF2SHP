// GIF2SHP.cpp
// 简易 GIF -> Westwood SHP(TS / RA2) 转换器
//
// 依赖：stb_image.h
// 把 stb_image.h 放在本 cpp 同目录即可。
//
// 编译要求：C++17
//
// 用法 1：交互模式
//   .\GIF2SHP.exe
//   makeshp test.gif test.shp cameo.pal
//   makeshp a.gif a.shp unittem.pal
//   exit
//
// 用法 2：直接命令
//   .\GIF2SHP.exe makeshp test.gif test.shp cameo.pal
//
// 用法 3：兼容旧格式
//   .\GIF2SHP.exe test.gif test.shp cameo.pal
//
// 路径规则：
//   如果输入的是 test.gif / test.shp / cameo.pal 这种没有目录的文件名，
//   程序会默认到 exe 所在目录下查找或输出。
//   如果输入的是 C:\xxx\a.gif、.\a.gif、..\a.gif、folder\a.gif，
//   程序会按你输入的路径处理。
#define NOMINMAX

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <vector>
#include <array>
#include <string>
#include <fstream>
#include <iostream>
#include <algorithm>
#include <stdexcept>
#include <iterator>
#include <limits>
#include <sstream>
#include <cctype>
#include <windows.h>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#pragma pack(push, 1)

struct ShpHeader {
    uint16_t zero;        // usually 0
    uint16_t width;       // full width
    uint16_t height;      // full height
    uint16_t frameCount;  // frame count
};

// SHP(TS / RA2) frame header, 24 bytes
struct ShpFrameInfo {
    uint16_t x;
    uint16_t y;
    uint16_t width;
    uint16_t height;

    uint8_t flags;
    uint8_t align[3];

    uint8_t frameColor[4];

    uint32_t reserved;
    uint32_t dataOffset;
};

#pragma pack(pop)

static_assert(sizeof(ShpHeader) == 8, "ShpHeader size must be 8");
static_assert(sizeof(ShpFrameInfo) == 24, "ShpFrameInfo size must be 24");

struct Rgba {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
};

static void append_bytes(std::vector<uint8_t>& out, const void* p, size_t n) {
    const uint8_t* b = static_cast<const uint8_t*>(p);
    out.insert(out.end(), b, b + n);
}

static std::vector<uint8_t> read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        throw std::runtime_error("无法打开文件: " + path);
    }

    f.seekg(0, std::ios::end);
    size_t size = static_cast<size_t>(f.tellg());
    f.seekg(0, std::ios::beg);

    std::vector<uint8_t> data(size);

    if (size > 0) {
        f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
    }

    if (!f && size > 0) {
        throw std::runtime_error("读取文件失败: " + path);
    }

    return data;
}
static std::string get_exe_dir() {
    char buffer[MAX_PATH]{};

    DWORD len = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        throw std::runtime_error("无法获取 EXE 路径");
    }

    std::string path(buffer);

    size_t pos = path.find_last_of("\\/");
    if (pos == std::string::npos) {
        return ".";
    }

    return path.substr(0, pos);
}

static bool is_absolute_or_has_parent(const std::string& path) {
    if (path.empty()) {
        return false;
    }

    // C:\xxx
    if (path.size() >= 3 &&
        std::isalpha(static_cast<unsigned char>(path[0])) &&
        path[1] == ':' &&
        (path[2] == '\\' || path[2] == '/')) {
        return true;
    }

    // \\server\share
    if (path.size() >= 2 &&
        path[0] == '\\' &&
        path[1] == '\\') {
        return true;
    }

    // .\xxx 或 ../xxx 或 folder\xxx
    if (path.find('\\') != std::string::npos ||
        path.find('/') != std::string::npos) {
        return true;
    }

    return false;
}

static std::string join_path(const std::string& dir, const std::string& file) {
    if (dir.empty()) {
        return file;
    }

    char last = dir.back();
    if (last == '\\' || last == '/') {
        return dir + file;
    }

    return dir + "\\" + file;
}

static std::string resolve_path_by_exe_dir(
    const std::string& input,
    const std::string& exeDir
) {
    if (is_absolute_or_has_parent(input)) {
        return input;
    }

    return join_path(exeDir, input);
}
// 读取 WW PAL。
// 常见 .pal 是 768 字节：256 * RGB。
// 通道通常是 0~63，需要转换到 0~255。
static std::vector<Rgba> load_westwood_pal(const std::string& path) {
    std::vector<uint8_t> bytes = read_file(path);

    if (bytes.size() < 256 * 3) {
        throw std::runtime_error("PAL 文件太小，正常 Westwood PAL 至少应为 768 字节: " + path);
    }

    std::vector<Rgba> pal(256);

    for (int i = 0; i < 256; ++i) {
        uint8_t r6 = bytes[i * 3 + 0];
        uint8_t g6 = bytes[i * 3 + 1];
        uint8_t b6 = bytes[i * 3 + 2];

        // 兼容 0~63 调色板。
        // 63 -> 255。
        pal[i] = {
            static_cast<uint8_t>((int(r6) * 255) / 63),
            static_cast<uint8_t>((int(g6) * 255) / 63),
            static_cast<uint8_t>((int(b6) * 255) / 63),
            255
        };
    }

    // SHP 中 index 0 通常作为透明。
    pal[0].a = 0;

    return pal;
}

static int color_distance_sq(const Rgba& a, const Rgba& b) {
    int dr = int(a.r) - int(b.r);
    int dg = int(a.g) - int(b.g);
    int db = int(a.b) - int(b.b);

    // 稍微偏向人眼感知：绿色权重更高。
    return dr * dr * 30 + dg * dg * 59 + db * db * 11;
}

// 找最近的 palette index。
// alpha 小于阈值的像素转成透明 index 0。
// 普通像素从 1~255 中找，不会映射到 0。
// 默认跳过 16~31 remap 色，防止普通图被映射成所属色。
static uint8_t nearest_palette_index(
    const Rgba& c,
    const std::vector<Rgba>& pal,
    bool skipRemapColors
) {
    if (c.a < 128) {
        return 0;
    }

    int bestIndex = 1;
    int bestDist = std::numeric_limits<int>::max();

    for (int i = 1; i < 256; ++i) {
        if (skipRemapColors && i >= 16 && i <= 31) {
            continue;
        }

        int d = color_distance_sq(c, pal[i]);

        if (d < bestDist) {
            bestDist = d;
            bestIndex = i;

            if (d == 0) {
                break;
            }
        }
    }

    return static_cast<uint8_t>(bestIndex);
}

static std::vector<uint8_t> make_indexed_frame(
    const uint8_t* rgba,
    int w,
    int h,
    int frameIndex,
    const std::vector<Rgba>& pal,
    bool skipRemapColors
) {
    std::vector<uint8_t> indexed(w * h);

    const int frameOffset = frameIndex * w * h * 4;

    for (int i = 0; i < w * h; ++i) {
        Rgba c{
            rgba[frameOffset + i * 4 + 0],
            rgba[frameOffset + i * 4 + 1],
            rgba[frameOffset + i * 4 + 2],
            rgba[frameOffset + i * 4 + 3]
        };

        indexed[i] = nearest_palette_index(c, pal, skipRemapColors);
    }

    return indexed;
}

static std::array<uint8_t, 4> calc_frame_color(
    const std::vector<uint8_t>& indexed,
    const std::vector<Rgba>& pal
) {
    uint64_t sr = 0;
    uint64_t sg = 0;
    uint64_t sb = 0;
    uint64_t count = 0;

    for (uint8_t idx : indexed) {
        if (idx == 0) {
            continue;
        }

        sr += pal[idx].r;
        sg += pal[idx].g;
        sb += pal[idx].b;
        ++count;
    }

    if (count == 0) {
        return { 0, 0, 0, 0 };
    }

    return {
        static_cast<uint8_t>(sr / count),
        static_cast<uint8_t>(sg / count),
        static_cast<uint8_t>(sb / count),
        0
    };
}

// 保存未压缩 SHP(TS / RA2)。
// 未压缩帧数据就是 width * height 个 palette index。
static void save_shp_ts_uncompressed(
    const std::string& outputPath,
    const uint8_t* rgba,
    int w,
    int h,
    int frames,
    const std::vector<Rgba>& pal
) {
    if (w <= 0 || h <= 0 || frames <= 0) {
        throw std::runtime_error("GIF 尺寸或帧数无效");
    }

    if (w > 65535 || h > 65535 || frames > 65535) {
        throw std::runtime_error("尺寸或帧数超过 SHP uint16 限制");
    }

    const bool skipRemapColors = true;

    std::vector<ShpFrameInfo> infos(frames);
    std::vector<std::vector<uint8_t>> frameData(frames);

    for (int i = 0; i < frames; ++i) {
        std::vector<uint8_t> indexed = make_indexed_frame(
            rgba,
            w,
            h,
            i,
            pal,
            skipRemapColors
        );

        std::array<uint8_t, 4> avg = calc_frame_color(indexed, pal);

        ShpFrameInfo info{};
        info.x = 0;
        info.y = 0;
        info.width = static_cast<uint16_t>(w);
        info.height = static_cast<uint16_t>(h);

        // flags = 0 表示未压缩。
        // 每帧数据直接是 width * height 字节。
        info.flags = 0;
        info.align[0] = 0;
        info.align[1] = 0;
        info.align[2] = 0;

        info.frameColor[0] = avg[0];
        info.frameColor[1] = avg[1];
        info.frameColor[2] = avg[2];
        info.frameColor[3] = avg[3];

        info.reserved = 0;
        info.dataOffset = 0;

        infos[i] = info;
        frameData[i] = std::move(indexed);
    }

    std::vector<uint8_t> out;

    ShpHeader header{};
    header.zero = 0;
    header.width = static_cast<uint16_t>(w);
    header.height = static_cast<uint16_t>(h);
    header.frameCount = static_cast<uint16_t>(frames);

    append_bytes(out, &header, sizeof(header));

    size_t infoTableOffset = out.size();
    out.resize(out.size() + sizeof(ShpFrameInfo) * frames);

    for (int i = 0; i < frames; ++i) {
        // 部分工具对对齐较宽容。
        // 这里保留 8 字节对齐习惯。
        while (out.size() % 8 != 0) {
            out.push_back(0);
        }

        infos[i].dataOffset = static_cast<uint32_t>(out.size());

        append_bytes(
            out,
            frameData[i].data(),
            frameData[i].size()
        );
    }

    std::memcpy(
        out.data() + infoTableOffset,
        infos.data(),
        sizeof(ShpFrameInfo) * frames
    );

    std::ofstream f(outputPath, std::ios::binary);
    if (!f) {
        throw std::runtime_error("无法创建输出文件: " + outputPath);
    }

    f.write(
        reinterpret_cast<const char*>(out.data()),
        static_cast<std::streamsize>(out.size())
    );

    if (!f) {
        throw std::runtime_error("写入输出文件失败: " + outputPath);
    }

    std::cout << "已输出 SHP: " << outputPath << "\n";
    std::cout << "尺寸: " << w << "x" << h << "\n";
    std::cout << "帧数: " << frames << "\n";
    std::cout << "格式: 未压缩 SHP(TS / RA2)\n";
    std::cout << "提示: 如果 OS SHP Builder 中颜色不对，请确认打开时选择的 PAL 与转换时相同。\n";
}

// 简单命令行分割，支持双引号路径。
// 例如：
// makeshp "C:\a b\cat.gif" "D:\out\cat.shp" "D:\pal\cameo.pal"
static std::vector<std::string> split_command_line(const std::string& line) {
    std::vector<std::string> args;
    std::string current;
    bool inQuotes = false;

    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];

        if (c == '"') {
            inQuotes = !inQuotes;
            continue;
        }

        if (std::isspace(static_cast<unsigned char>(c)) && !inQuotes) {
            if (!current.empty()) {
                args.push_back(current);
                current.clear();
            }
        }
        else {
            current.push_back(c);
        }
    }

    if (!current.empty()) {
        args.push_back(current);
    }

    return args;
}

static void print_help() {
    std::cout << "\n命令列表:\n";
    std::cout << "  makeshp <gif> <outshp> <palette>\n";
    std::cout << "      将 GIF 转换为 SHP。\n";
    std::cout << "      如果路径没有目录，默认使用 exe 所在目录。\n\n";

    std::cout << "  help\n";
    std::cout << "      显示帮助。\n\n";

    std::cout << "  exit\n";
    std::cout << "      退出程序。\n\n";

    std::cout << "示例:\n";
    std::cout << "  makeshp test.gif test.shp cameo.pal\n";
    std::cout << "  makeshp cat.gif cat.shp unittem.pal\n";
    std::cout << "  makeshp \"C:\\input files\\cat.gif\" \"C:\\out files\\cat.shp\" \"C:\\pal\\cameo.pal\"\n\n";
}

static bool convert_gif_to_shp_command(
    const std::string& inputPathRaw,
    const std::string& outputPathRaw,
    const std::string& palPathRaw,
    const std::string& exeDir
) {
    uint8_t* rgba = nullptr;
    int* delays = nullptr;

    try {
        std::string inputPath = resolve_path_by_exe_dir(inputPathRaw, exeDir);
        std::string outputPath = resolve_path_by_exe_dir(outputPathRaw, exeDir);
        std::string palPath = resolve_path_by_exe_dir(palPathRaw, exeDir);

        std::cout << "\n========== GIF -> SHP ==========\n";
        std::cout << "EXE 目录: " << exeDir << "\n";
        std::cout << "输入 GIF: " << inputPath << "\n";
        std::cout << "输出 SHP: " << outputPath << "\n";
        std::cout << "使用 PAL: " << palPath << "\n";

        std::vector<Rgba> pal = load_westwood_pal(palPath);
        std::vector<uint8_t> gifBytes = read_file(inputPath);

        int w = 0;
        int h = 0;
        int frames = 0;
        int comp = 0;

        rgba = stbi_load_gif_from_memory(
            gifBytes.data(),
            static_cast<int>(gifBytes.size()),
            &delays,
            &w,
            &h,
            &frames,
            &comp,
            4
        );

        if (!rgba) {
            throw std::runtime_error(
                std::string("GIF 读取失败: ") + stbi_failure_reason()
            );
        }

        save_shp_ts_uncompressed(
            outputPath,
            rgba,
            w,
            h,
            frames,
            pal
        );

        STBI_FREE(rgba);
        STBI_FREE(delays);

        rgba = nullptr;
        delays = nullptr;

        std::cout << "转换成功。\n";
        std::cout << "================================\n\n";
        return true;
    }
    catch (const std::exception& e) {
        if (rgba) {
            STBI_FREE(rgba);
            rgba = nullptr;
        }

        if (delays) {
            STBI_FREE(delays);
            delays = nullptr;
        }

        std::cerr << "转换失败: " << e.what() << "\n";
        std::cerr << "程序不会退出，可以继续输入下一条 makeshp 命令。\n\n";
        return false;
    }
}

static int handle_command_args(
    const std::vector<std::string>& args,
    const std::string& exeDir
) {
    if (args.empty()) {
        return 0;
    }

    const std::string& cmd = args[0];

    if (cmd == "help" || cmd == "?") {
        print_help();
        return 0;
    }

    if (cmd == "exit" || cmd == "quit") {
        return 1;
    }

    if (cmd == "makeshp") {
        if (args.size() != 4) {
            std::cerr << "参数错误。\n";
            std::cerr << "正确用法: makeshp <gif> <outshp> <palette>\n";
            std::cerr << "示例: makeshp test.gif test.shp cameo.pal\n\n";
            return 0;
        }

        convert_gif_to_shp_command(args[1], args[2], args[3], exeDir);
        return 0;
    }

    std::cerr << "未知命令: " << cmd << "\n";
    std::cerr << "输入 help 查看命令列表。\n\n";
    return 0;
}

int main(int argc, char** argv) {
    try {
        std::string exeDir = get_exe_dir();

        // .\GIF2SHP.exe makeshp input.gif output.shp palette.pal
        if (argc >= 2) {
            std::vector<std::string> args;

            for (int i = 1; i < argc; ++i) {
                args.push_back(argv[i]);
            }

            // .\GIF2SHP.exe input.gif output.shp palette.pal
            if (args.size() == 3) {
                bool ok = convert_gif_to_shp_command(
                    args[0],
                    args[1],
                    args[2],
                    exeDir
                );

                return ok ? 0 : 1;
            }

            // .\GIF2SHP.exe makeshp input.gif output.shp palette.pal
            handle_command_args(args, exeDir);
            return 0;
        }

        std::cout << "GIF2SHP Command Tool\n";
        std::cout << "EXE 目录: " << exeDir << "\n";
        std::cout << "输入 help 查看命令。\n";
        std::cout << "输入 exit 退出。\n\n";

        std::string line;

        while (true) {
            std::cout << "GIF2SHP> ";

            if (!std::getline(std::cin, line)) {
                break;
            }

            if (line.empty()) {
                continue;
            }

            std::vector<std::string> args = split_command_line(line);

            int result = handle_command_args(args, exeDir);
            if (result == 1) {
                break;
            }
        }

        std::cout << "已退出。\n";
        return 0;
    }
    catch (const std::exception& e) {
        std::cerr << "严重错误: " << e.what() << "\n";
        return 1;
    }
}