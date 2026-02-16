#pragma once

#include "work_queue.h"
#include <string>
#include <regex>
#include <atomic>
#include <mutex>
#include <cstdint>

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
#else
  #include <sys/mman.h>
  #include <sys/stat.h>
  #include <fcntl.h>
  #include <unistd.h>
  #include <dirent.h>
#endif

struct SearchOptions {
    std::string base_dir    = ".";
    std::string pattern;
    bool search_content     = false;
    bool ignore_case        = false;
    bool files_only         = false;
    bool show_stats         = false;
    bool no_color           = false;
    bool search_all         = false;  // include hidden/VCS dirs
    int  num_threads        = 0;      // 0 = auto (hardware_concurrency)
    size_t max_file_size    = 256ULL * 1024 * 1024;
};

struct SearchStats {
    std::atomic<uint64_t> files_scanned{0};
    std::atomic<uint64_t> dirs_scanned{0};
    std::atomic<uint64_t> matches{0};
    std::atomic<uint64_t> errors{0};
    std::atomic<uint64_t> bytes_searched{0};
};

// RAII cross-platform memory-mapped file reader
class MappedFile {
public:
    MappedFile() = default;
    ~MappedFile() { close(); }
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    bool open(const std::string& path, size_t max_size);
    void close();
    const char* data() const { return data_; }
    size_t size() const      { return size_; }

private:
    const char* data_ = nullptr;
    size_t      size_ = 0;
#ifdef _WIN32
    HANDLE file_handle_    = INVALID_HANDLE_VALUE;
    HANDLE mapping_handle_ = nullptr;
#else
    int fd_ = -1;
#endif
};

class Searcher {
public:
    explicit Searcher(const SearchOptions& opts);
    const SearchStats& run();

private:
    void worker();
    void process_directory(const std::string& path);
    void match_filename(const std::string& filepath, const std::string& name);
    void search_file(const std::string& filepath);
    void search_mapped_literal(const std::string& fp, const char* data, size_t size);
    void search_mapped_regex(const std::string& fp, const char* data, size_t size);
    void format_match(std::string& buf, const std::string& fp, int line,
                      const char* start, size_t len);

    static bool is_binary(const char* data, size_t len);
    static bool is_skip_dir(const char* name);
    void output(const std::string& text);

    SearchOptions opts_;
    std::regex    regex_;
    bool          literal_mode_ = false;
    std::string   literal_needle_;
    std::string   literal_needle_lower_;  // pre-lowered for case-insensitive

    WorkQueue<std::string> dir_queue_;
    SearchStats   stats_;
    std::mutex    out_mtx_;
    bool          use_color_ = false;
};
