#include "searcher.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>

#ifndef _WIN32
#include <csignal>
#endif

static void print_help(const char* prog) {
    fprintf(stderr,
        "Usage: %s [OPTIONS] <pattern>\n"
        "\n"
        "Fast parallel file search tool.\n"
        "\n"
        "Arguments:\n"
        "  <pattern>                Regex pattern to match\n"
        "\n"
        "Options:\n"
        "  -d, --dir <PATH>         Base directory [default: .]\n"
        "  -c, --content            Search file contents (default: filenames)\n"
        "  -i, --ignore-case        Case-insensitive matching\n"
        "  -l, --files-only         Only print filenames (content mode)\n"
        "  -j, --threads <N>        Worker thread count [default: CPU count]\n"
        "  -a, --all                Include hidden/VCS directories (.git, etc.)\n"
        "  -s, --stats              Print search statistics to stderr\n"
        "      --max-size <BYTES>   Max file size for content search [default: 256M]\n"
        "                           Supports suffixes: k/K, m/M, g/G\n"
        "      --no-color           Disable colored output\n"
        "  -h, --help               Show this help\n"
        "\n"
        "Examples:\n"
        "  %s '\\.cpp$'                     Find files ending in .cpp\n"
        "  %s -c 'TODO|FIXME'              Search contents for TODO or FIXME\n"
        "  %s -c -i 'error' -d /var/log    Case-insensitive in /var/log\n"
        "  %s -c -l 'main' -d src          List files containing 'main'\n",
        prog, prog, prog, prog, prog);
}

static size_t parse_size(const char* s) {
    char* end;
    unsigned long long val = strtoull(s, &end, 10);
    switch (*end) {
    case 'k': case 'K': val *= 1024ULL; break;
    case 'm': case 'M': val *= 1024ULL * 1024; break;
    case 'g': case 'G': val *= 1024ULL * 1024 * 1024; break;
    }
    return static_cast<size_t>(val);
}

int main(int argc, char* argv[]) {
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif

    // Use a large stdout buffer for throughput when piping
    static char out_buf[64 * 1024];
    setvbuf(stdout, out_buf, _IOFBF, sizeof(out_buf));

    SearchOptions opts;
    const char* pattern = nullptr;

    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];

        if (strcmp(arg, "--") == 0) {
            if (i + 1 < argc) pattern = argv[++i];
            break;
        }

        if (arg[0] == '-' && arg[1] != '\0') {
            if      (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0)
                { print_help(argv[0]); return 0; }
            else if (strcmp(arg, "-c") == 0 || strcmp(arg, "--content") == 0)
                opts.search_content = true;
            else if (strcmp(arg, "-i") == 0 || strcmp(arg, "--ignore-case") == 0)
                opts.ignore_case = true;
            else if (strcmp(arg, "-l") == 0 || strcmp(arg, "--files-only") == 0)
                opts.files_only = true;
            else if (strcmp(arg, "-a") == 0 || strcmp(arg, "--all") == 0)
                opts.search_all = true;
            else if (strcmp(arg, "-s") == 0 || strcmp(arg, "--stats") == 0)
                opts.show_stats = true;
            else if (strcmp(arg, "--no-color") == 0)
                opts.no_color = true;
            else if (strcmp(arg, "-d") == 0 || strcmp(arg, "--dir") == 0) {
                if (++i >= argc) { fprintf(stderr, "Error: %s requires an argument\n", arg); return 1; }
                opts.base_dir = argv[i];
            }
            else if (strcmp(arg, "-j") == 0 || strcmp(arg, "--threads") == 0) {
                if (++i >= argc) { fprintf(stderr, "Error: %s requires an argument\n", arg); return 1; }
                opts.num_threads = atoi(argv[i]);
            }
            else if (strcmp(arg, "--max-size") == 0) {
                if (++i >= argc) { fprintf(stderr, "Error: %s requires an argument\n", arg); return 1; }
                opts.max_file_size = parse_size(argv[i]);
            }
            else {
                fprintf(stderr, "Unknown option: %s\nUse -h for help.\n", arg);
                return 1;
            }
        } else {
            if (pattern) {
                fprintf(stderr, "Error: unexpected argument '%s' (pattern already set)\n", arg);
                return 1;
            }
            pattern = arg;
        }
    }

    if (!pattern) {
        fprintf(stderr, "Error: no search pattern specified\n\n");
        print_help(argv[0]);
        return 1;
    }

    opts.pattern = pattern;

    try {
        auto t0 = std::chrono::steady_clock::now();
        Searcher searcher(opts);
        const auto& stats = searcher.run();
        fflush(stdout);
        auto t1 = std::chrono::steady_clock::now();

        if (opts.show_stats) {
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
            fprintf(stderr, "\n--- Search Statistics ---\n");
            fprintf(stderr, "Time:           %lld ms\n", static_cast<long long>(ms));
            fprintf(stderr, "Directories:    %llu\n",
                static_cast<unsigned long long>(stats.dirs_scanned.load()));
            fprintf(stderr, "Files scanned:  %llu\n",
                static_cast<unsigned long long>(stats.files_scanned.load()));
            fprintf(stderr, "Matches:        %llu\n",
                static_cast<unsigned long long>(stats.matches.load()));
            if (opts.search_content) {
                double mb = stats.bytes_searched.load() / (1024.0 * 1024.0);
                fprintf(stderr, "Data searched:  %.1f MB\n", mb);
                if (ms > 0) {
                    fprintf(stderr, "Throughput:     %.1f MB/s\n",
                            mb / (ms / 1000.0));
                }
            }
            fprintf(stderr, "Errors:         %llu\n",
                static_cast<unsigned long long>(stats.errors.load()));
        }

        return stats.matches.load() > 0 ? 0 : 1;
    } catch (const std::regex_error& e) {
        fprintf(stderr, "Invalid regex: %s\n", e.what());
        return 2;
    } catch (const std::exception& e) {
        fprintf(stderr, "Error: %s\n", e.what());
        return 2;
    }
}
