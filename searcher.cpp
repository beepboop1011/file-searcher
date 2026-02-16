#include "searcher.h"
#include <thread>
#include <vector>
#include <algorithm>
#include <cstring>
#include <cstdio>
#include <cctype>

// ---------------------------------------------------------------------------
// Portable fast substring search (replaces GNU memmem)
// Uses memchr for first-byte scan which is typically SIMD-optimized.
// ---------------------------------------------------------------------------
static const void* fast_find(const void* haystack, size_t hlen,
                             const void* needle, size_t nlen) {
    if (nlen == 0) return haystack;
    if (hlen < nlen) return nullptr;
    auto h   = static_cast<const unsigned char*>(haystack);
    auto n   = static_cast<const unsigned char*>(needle);
    auto end = h + hlen - nlen;
    while (h <= end) {
        auto p = static_cast<const unsigned char*>(
            memchr(h, n[0], static_cast<size_t>(end - h + 1)));
        if (!p) return nullptr;
        if (nlen == 1 || memcmp(p + 1, n + 1, nlen - 1) == 0) return p;
        h = p + 1;
    }
    return nullptr;
}

// Case-insensitive substring search. needle_lower must already be lowercase.
static const void* ci_find(const void* haystack, size_t hlen,
                           const void* needle_lower, size_t nlen) {
    if (nlen == 0) return haystack;
    if (hlen < nlen) return nullptr;
    auto h   = static_cast<const unsigned char*>(haystack);
    auto n   = static_cast<const unsigned char*>(needle_lower);
    auto end = h + hlen - nlen;
    for (; h <= end; ++h) {
        if (static_cast<unsigned char>(tolower(h[0])) == n[0]) {
            bool ok = true;
            for (size_t i = 1; i < nlen; ++i) {
                if (static_cast<unsigned char>(tolower(h[i])) != n[i]) {
                    ok = false;
                    break;
                }
            }
            if (ok) return h;
        }
    }
    return nullptr;
}

static bool has_regex_metachar(const std::string& s) {
    for (char c : s)
        switch (c) {
        case '.': case '*': case '+': case '?': case '[': case ']':
        case '(': case ')': case '{': case '}': case '|': case '^':
        case '$': case '\\': return true;
        }
    return false;
}

static std::string str_lower(const std::string& s) {
    std::string r(s.size(), '\0');
    std::transform(s.begin(), s.end(), r.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return r;
}

// ANSI color codes
static const char* C_PATH  = "\033[35m";   // magenta
static const char* C_LINE  = "\033[32m";   // green
static const char* C_RESET = "\033[0m";

// ---------------------------------------------------------------------------
// MappedFile
// ---------------------------------------------------------------------------
#ifdef _WIN32

bool MappedFile::open(const std::string& path, size_t max_size) {
    file_handle_ = CreateFileA(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file_handle_ == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER li;
    if (!GetFileSizeEx(file_handle_, &li))      { close(); return false; }
    size_ = static_cast<size_t>(li.QuadPart);
    if (size_ == 0 || size_ > max_size)         { close(); return false; }

    mapping_handle_ = CreateFileMappingA(
        file_handle_, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mapping_handle_)                       { close(); return false; }

    data_ = static_cast<const char*>(
        MapViewOfFile(mapping_handle_, FILE_MAP_READ, 0, 0, 0));
    if (!data_)                                 { close(); return false; }
    return true;
}

void MappedFile::close() {
    if (data_)           { UnmapViewOfFile(data_);      data_ = nullptr; }
    if (mapping_handle_) { CloseHandle(mapping_handle_); mapping_handle_ = nullptr; }
    if (file_handle_ != INVALID_HANDLE_VALUE)
                         { CloseHandle(file_handle_);    file_handle_ = INVALID_HANDLE_VALUE; }
    size_ = 0;
}

#else // POSIX

bool MappedFile::open(const std::string& path, size_t max_size) {
    fd_ = ::open(path.c_str(), O_RDONLY);
    if (fd_ < 0) return false;

    struct stat st;
    if (fstat(fd_, &st) != 0)           { close(); return false; }
    size_ = static_cast<size_t>(st.st_size);
    if (size_ == 0 || size_ > max_size) { close(); return false; }

    data_ = static_cast<const char*>(
        mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd_, 0));
    if (data_ == MAP_FAILED) { data_ = nullptr; close(); return false; }

#ifdef MADV_SEQUENTIAL
    madvise(const_cast<char*>(data_), size_, MADV_SEQUENTIAL);
#endif
    return true;
}

void MappedFile::close() {
    if (data_)     { munmap(const_cast<char*>(data_), size_); data_ = nullptr; }
    if (fd_ >= 0)  { ::close(fd_); fd_ = -1; }
    size_ = 0;
}

#endif

// ---------------------------------------------------------------------------
// Searcher
// ---------------------------------------------------------------------------

Searcher::Searcher(const SearchOptions& opts) : opts_(opts) {
#ifdef _WIN32
    use_color_ = !opts_.no_color;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD m = 0;
        if (GetConsoleMode(h, &m))
            SetConsoleMode(h, m | 0x0004u);  // ENABLE_VIRTUAL_TERMINAL_PROCESSING
    }
#else
    use_color_ = !opts_.no_color && isatty(STDOUT_FILENO);
#endif

    // Detect literal (non-regex) patterns for fast path
    if (!has_regex_metachar(opts_.pattern)) {
        literal_mode_  = true;
        literal_needle_ = opts_.pattern;
        if (opts_.ignore_case)
            literal_needle_lower_ = str_lower(opts_.pattern);
    }

    auto flags = std::regex::ECMAScript | std::regex::optimize;
    if (opts_.ignore_case) flags |= std::regex::icase;
    regex_ = std::regex(opts_.pattern, flags);
}

const SearchStats& Searcher::run() {
    int nt = opts_.num_threads;
    if (nt <= 0) nt = static_cast<int>(std::thread::hardware_concurrency());
    if (nt <= 0) nt = 4;

    dir_queue_.push(opts_.base_dir);

    std::vector<std::thread> threads;
    threads.reserve(nt);
    for (int i = 0; i < nt; ++i)
        threads.emplace_back(&Searcher::worker, this);
    for (auto& t : threads)
        t.join();

    return stats_;  // return reference to member
}

void Searcher::worker() {
    std::string dir;
    while (dir_queue_.pop(dir)) {
        process_directory(dir);
        dir_queue_.task_done();
    }
}

bool Searcher::is_skip_dir(const char* name) {
    return strcmp(name, ".git") == 0
        || strcmp(name, ".svn") == 0
        || strcmp(name, ".hg")  == 0
        || strcmp(name, "node_modules") == 0
        || strcmp(name, "__pycache__")  == 0;
}

// ---------------------------------------------------------------------------
// Directory traversal  (platform-specific low-level APIs)
// ---------------------------------------------------------------------------
#ifdef _WIN32

void Searcher::process_directory(const std::string& path) {
    WIN32_FIND_DATAA ffd;
    std::string pattern = path + "\\*";
    HANDLE hFind = FindFirstFileA(pattern.c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE) { stats_.errors++; return; }

    std::vector<std::string> subdirs;

    do {
        const char* name = ffd.cFileName;
        if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))
            continue;

        std::string full = path + "\\" + name;

        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!opts_.search_all && is_skip_dir(name)) continue;
            subdirs.push_back(std::move(full));
        } else {
            stats_.files_scanned++;
            if (opts_.search_content)
                search_file(full);
            else
                match_filename(full, name);
        }
    } while (FindNextFileA(hFind, &ffd));

    FindClose(hFind);
    dir_queue_.push_bulk(subdirs);
    stats_.dirs_scanned++;
}

#else // POSIX

void Searcher::process_directory(const std::string& path) {
    DIR* dir = opendir(path.c_str());
    if (!dir) { stats_.errors++; return; }

    std::vector<std::string> subdirs;
    struct dirent* ent;

    while ((ent = readdir(dir)) != nullptr) {
        const char* name = ent->d_name;
        if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))
            continue;

        std::string full = path + "/" + name;
        bool is_dir  = false;
        bool is_file = false;

#ifdef DT_DIR
        if      (ent->d_type == DT_DIR) is_dir  = true;
        else if (ent->d_type == DT_REG) is_file = true;
        else {
            // DT_UNKNOWN / DT_LNK / other - fall back to stat
            struct stat st;
            if (stat(full.c_str(), &st) == 0) {
                is_dir  = S_ISDIR(st.st_mode);
                is_file = S_ISREG(st.st_mode);
            }
        }
#else
        struct stat st;
        if (stat(full.c_str(), &st) == 0) {
            is_dir  = S_ISDIR(st.st_mode);
            is_file = S_ISREG(st.st_mode);
        }
#endif

        if (is_dir) {
            if (!opts_.search_all && is_skip_dir(name)) continue;
            subdirs.push_back(std::move(full));
        } else if (is_file) {
            stats_.files_scanned++;
            if (opts_.search_content)
                search_file(full);
            else
                match_filename(full, name);
        }
    }

    closedir(dir);
    dir_queue_.push_bulk(subdirs);
    stats_.dirs_scanned++;
}

#endif

// ---------------------------------------------------------------------------
// Filename matching
// ---------------------------------------------------------------------------
void Searcher::match_filename(const std::string& filepath, const std::string& name) {
    bool matched;
    if (literal_mode_) {
        if (opts_.ignore_case)
            matched = str_lower(name).find(literal_needle_lower_) != std::string::npos;
        else
            matched = name.find(literal_needle_) != std::string::npos;
    } else {
        matched = std::regex_search(name, regex_);
    }

    if (matched) {
        stats_.matches++;
        if (use_color_)
            output(std::string(C_PATH) + filepath + C_RESET + "\n");
        else
            output(filepath + "\n");
    }
}

// ---------------------------------------------------------------------------
// Content search
// ---------------------------------------------------------------------------
bool Searcher::is_binary(const char* data, size_t len) {
    return memchr(data, '\0', len) != nullptr;
}

void Searcher::search_file(const std::string& filepath) {
    MappedFile mf;
    if (!mf.open(filepath, opts_.max_file_size)) return;

    stats_.bytes_searched += mf.size();

    // Skip binary files (check first 512 bytes for null)
    size_t check_len = mf.size() < 512 ? mf.size() : 512;
    if (is_binary(mf.data(), check_len))
        return;

    if (literal_mode_)
        search_mapped_literal(filepath, mf.data(), mf.size());
    else
        search_mapped_regex(filepath, mf.data(), mf.size());
}

void Searcher::format_match(std::string& buf, const std::string& fp,
                            int line, const char* start, size_t len) {
    if (use_color_) {
        buf += C_PATH;   buf.append(fp);                   buf += C_RESET;
        buf += ':';
        buf += C_LINE;   buf += std::to_string(line);      buf += C_RESET;
        buf += ':';
        buf.append(start, len);
        buf += '\n';
    } else {
        buf.append(fp);
        buf += ':';
        buf += std::to_string(line);
        buf += ':';
        buf.append(start, len);
        buf += '\n';
    }
}

void Searcher::search_mapped_literal(const std::string& fp,
                                     const char* data, size_t size) {
    const size_t nlen = opts_.ignore_case
        ? literal_needle_lower_.size()
        : literal_needle_.size();
    const char* needle = opts_.ignore_case
        ? literal_needle_lower_.c_str()
        : literal_needle_.c_str();

    // Quick whole-file reject for case-sensitive search
    if (!opts_.ignore_case && !fast_find(data, size, needle, nlen))
        return;

    const char* p   = data;
    const char* end = data + size;
    int line_num    = 1;
    std::string buf;
    bool found      = false;

    while (p < end) {
        const char* nl = static_cast<const char*>(memchr(p, '\n', end - p));
        const char* line_end = nl ? nl : end;
        size_t clen = static_cast<size_t>(line_end - p);
        if (clen > 0 && p[clen - 1] == '\r') --clen;

        bool hit;
        if (opts_.ignore_case)
            hit = ci_find(p, clen, needle, nlen) != nullptr;
        else
            hit = fast_find(p, clen, needle, nlen) != nullptr;

        if (hit) {
            found = true;
            stats_.matches++;
            if (opts_.files_only) break;
            format_match(buf, fp, line_num, p, clen);
        }

        p = nl ? nl + 1 : end;
        ++line_num;
    }

    if (found) {
        if (opts_.files_only) {
            if (use_color_)
                output(std::string(C_PATH) + fp + C_RESET + "\n");
            else
                output(fp + "\n");
        } else {
            output(buf);
        }
    }
}

void Searcher::search_mapped_regex(const std::string& fp,
                                   const char* data, size_t size) {
    const char* p   = data;
    const char* end = data + size;
    int line_num    = 1;
    std::string buf;
    bool found      = false;

    while (p < end) {
        const char* nl = static_cast<const char*>(memchr(p, '\n', end - p));
        const char* line_end = nl ? nl : end;
        size_t clen = static_cast<size_t>(line_end - p);
        if (clen > 0 && p[clen - 1] == '\r') --clen;

        if (std::regex_search(p, p + clen, regex_)) {
            found = true;
            stats_.matches++;
            if (opts_.files_only) break;
            format_match(buf, fp, line_num, p, clen);
        }

        p = nl ? nl + 1 : end;
        ++line_num;
    }

    if (found) {
        if (opts_.files_only) {
            if (use_color_)
                output(std::string(C_PATH) + fp + C_RESET + "\n");
            else
                output(fp + "\n");
        } else {
            output(buf);
        }
    }
}

void Searcher::output(const std::string& text) {
    std::lock_guard<std::mutex> lk(out_mtx_);
    fwrite(text.data(), 1, text.size(), stdout);
}
