#pragma once
#include <cstring>

#include "variant_file_codec.h"
#include "deferred_file_store.h"
#include <cerrno>
#include <cstdio>
#include <string_view>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>

namespace godot_files {

inline std::string resourceRoot;
inline std::string userRoot;

inline std::string path(std::string_view value, bool write = false) {
    const auto scheme = value.find("://");
    if (scheme == std::string_view::npos) return std::string(value);
    const auto root = value.substr(0, scheme);
    if (root == "res" && write) return {};
    const auto& base = root == "res" ? resourceRoot : userRoot;
    if ((root != "res" && root != "user") || base.empty()) return {};
    const auto relative = value.substr(scheme + 3);
    std::string joined = base;
    for (std::size_t start = 0; start < relative.size();) {
        const auto end = relative.find_first_of("/\\", start);
        const auto part = relative.substr(start, end - start);
        if (part == ".." || part.find('\0') != std::string_view::npos) return {};
        if (!part.empty() && part != ".") {
            joined += '/';
            joined += part;
        }
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return joined;
}

inline bool exists(const std::string& path, bool directory) {
    if(!directory && !userRoot.empty() && path.starts_with(userRoot+"/"))
        return bool(deferred_files::read(path));
    if(directory && !userRoot.empty() && (path==userRoot || path.starts_with(userRoot+"/")) && deferred_files::hasDirectory(path))return true;
    struct stat properties{};
    return !path.empty() && ::stat(path.c_str(), &properties) == 0 &&
           (directory ? S_ISDIR(properties.st_mode) : S_ISREG(properties.st_mode));
}

inline bool makeDirectories(const std::string& target) {
    if (target.empty()) return false;
    std::size_t offset = target.front() == '/' ? 1 : 0;
    while (true) {
        offset = target.find('/', offset);
        const auto directory = target.substr(0, offset);
        if (::mkdir(directory.c_str(), 0777) != 0 && !exists(directory, true)) return false;
        if (offset == std::string::npos) return true;
        ++offset;
    }
}

inline int removePath(const std::string& path) {
    if (path.empty()) return 31; // ERR_INVALID_PARAMETER
    if(!userRoot.empty() && path.starts_with(userRoot+"/"))
        return deferred_files::remove(path) ? 0 : 1;
    return std::remove(path.c_str()) == 0 ? 0 : (errno == ENOENT ? 7 : 1);
}

} // namespace godot_files

class FileAccess {
    std::FILE* file_ = nullptr;
    std::string memoryPath_;
    mutable std::vector<uint8_t> memoryBuffer_;
    mutable std::size_t memoryPosition_=0;
    deferred_files::Snapshot readSnapshot_;
    explicit FileAccess(std::FILE* file) : file_(file) {}

    bool write(const void* bytes, std::size_t size) const {
        if (!memoryPath_.empty()) {
            if (memoryPosition_ > variant_file::maxBytes || size > variant_file::maxBytes - memoryPosition_) return false;
            if (memoryBuffer_.size() < memoryPosition_ + size) memoryBuffer_.resize(memoryPosition_ + size);
            if (size) std::memcpy(memoryBuffer_.data() + memoryPosition_, bytes, size);
            memoryPosition_ += size;
            return true;
        }
        return file_ && std::fwrite(bytes, 1, size, file_) == size;
    }
    std::size_t read(void* bytes, std::size_t size) const {
        if (!memoryPath_.empty()) {
            const auto remaining = memoryPosition_ < memoryBuffer_.size() ? memoryBuffer_.size() - memoryPosition_ : 0;
            const auto count = std::min(size, remaining);
            if (count) std::memcpy(bytes, memoryBuffer_.data() + memoryPosition_, count);
            memoryPosition_ += count;
            return count;
        }
        return file_ ? std::fread(bytes, 1, size, file_) : 0;
    }
    template<class T>
    bool storeNumber(T number) const {
        uint8_t bytes[sizeof(T)];
        uint64_t remaining = number;
        for (unsigned i = 0; i < sizeof(T); ++i) {
            bytes[i] = static_cast<uint8_t>(remaining);
            remaining >>= 8;
        }
        return write(bytes, sizeof(bytes));
    }
    template<class T>
    T readNumber() const {
        uint8_t bytes[sizeof(T)];
        if(readSnapshot_ && get_position()+long(sizeof(T))>long(readSnapshot_->size())) return 0;
        if (read(bytes, sizeof(bytes)) != sizeof(bytes)) return 0;
        T number = 0;
        for (unsigned i = 0; i < sizeof(T); ++i)
            number |= static_cast<T>(static_cast<uint64_t>(bytes[i]) << (8 * i));
        return number;
    }

public:
    enum { READ = 1, WRITE = 2, READ_WRITE = 3, WRITE_READ = 7, COMPRESSION_GZIP = 3 };
    FileAccess(const FileAccess&) = delete;
    FileAccess& operator=(const FileAccess&) = delete;
    ~FileAccess() { close(); }

    static std::shared_ptr<FileAccess> open(const std::string& file, int mode) {
        const auto resolved = godot_files::path(file, mode != READ);
        if (resolved.empty()) return {};
        if(file.starts_with("user://")) {
            auto handle=std::shared_ptr<FileAccess>(new FileAccess(nullptr));
            if(mode==READ) {
                handle->readSnapshot_=deferred_files::read(resolved);
                if(!handle->readSnapshot_) return {};
                static char empty=0;
                handle->file_=::fmemopen(handle->readSnapshot_->empty() ? static_cast<void*>(&empty) :
                    static_cast<void*>(const_cast<uint8_t*>(handle->readSnapshot_->data())),std::max(size_t(1),handle->readSnapshot_->size()),"rb");
            } else if(mode==WRITE || mode==WRITE_READ || mode==READ_WRITE) {
                deferred_files::Snapshot previous;
                if(mode==READ_WRITE) {previous=deferred_files::read(resolved);if(!previous)return {};}
                // A byte buffer supports Godot's READ_WRITE semantics on
                // newlib, where open_memstream is write-only.
                handle->memoryPath_=resolved;
                if(previous) handle->memoryBuffer_.assign(previous->begin(),previous->end());
            }
            return handle->is_open() ? handle : nullptr;
        }
        const char* flags = nullptr;
        switch (mode) {
        case READ: flags = "rb"; break;
        case WRITE: flags = "wb"; break;
        case READ_WRITE: flags = "r+b"; break;
        case WRITE_READ: flags = "w+b"; break;
        default: return {};
        }
        auto* handle = std::fopen(resolved.c_str(), flags);
        return handle ? std::shared_ptr<FileAccess>(new FileAccess(handle)) : nullptr;
    }
    static bool file_exists(const std::string& file) { return godot_files::exists(godot_files::path(file), false); }
    static bool dir_exists(const std::string& dir) { return godot_files::exists(godot_files::path(dir), true); }
    bool is_open() const { return file_ != nullptr || !memoryPath_.empty(); }
    bool eof_reached() const { return !is_open() || (!memoryPath_.empty() ? memoryPosition_ >= memoryBuffer_.size() : (readSnapshot_ ? get_position()>=long(readSnapshot_->size()) : std::feof(file_))); }
    void close() {
        if(!memoryPath_.empty()) {
            deferred_files::write(memoryPath_,memoryBuffer_.data(),memoryBuffer_.size());
            memoryPath_.clear();memoryBuffer_.clear();memoryPosition_=0;
        }
        if(file_) std::fclose(std::exchange(file_,nullptr));
        readSnapshot_.reset();
    }
    void flush() {
        if(!memoryPath_.empty()) {
            deferred_files::write(memoryPath_,memoryBuffer_.data(),memoryBuffer_.size());
            deferred_files::flush();
        } else if(file_) std::fflush(file_);
    }
    void seek(long position) {
        if(position<0)return;
        if(!memoryPath_.empty()) memoryPosition_=static_cast<std::size_t>(position);
        else if(file_) std::fseek(file_,position,SEEK_SET);
    }
    long get_position() const { return !memoryPath_.empty() ? static_cast<long>(memoryPosition_) : (file_ ? std::ftell(file_) : 0); }
    long get_length() const {
        if(!memoryPath_.empty()) return static_cast<long>(memoryBuffer_.size());
        if(readSnapshot_) return readSnapshot_->size();
        const auto position = get_position();
        if (!file_ || position < 0 || std::fseek(file_, 0, SEEK_END) != 0) return 0;
        const auto size = std::ftell(file_);
        std::fseek(file_, position, SEEK_SET);
        return std::max(size, 0L);
    }

    bool store_8(int value) const { return storeNumber(static_cast<uint8_t>(value)); }
    bool store_16(int value) const { return storeNumber(static_cast<uint16_t>(value)); }
    bool store_32(uint32_t value) const { return storeNumber(value); }
    bool store_64(uint64_t value) const { return storeNumber(value); }
    bool store_float(float value) const { return store_32(std::bit_cast<uint32_t>(value)); }
    bool store_double(double value) const { return store_64(std::bit_cast<uint64_t>(value)); }
    int get_8() const { return readNumber<uint8_t>(); }
    int get_16() const { return readNumber<uint16_t>(); }
    uint32_t get_32() const { return readNumber<uint32_t>(); }
    uint64_t get_64() const { return readNumber<uint64_t>(); }
    float get_float() const { return std::bit_cast<float>(get_32()); }
    double get_double() const { return std::bit_cast<double>(get_64()); }
    bool store_string(const std::string& value) const { return write(value.data(), value.size()); }
    bool store_line(const std::string& value) const { return store_string(value) && store_8('\n'); }

    std::string get_line() {
        std::string line;
        if (!is_open() || (readSnapshot_ && get_position()>=long(readSnapshot_->size()))) return line;
        unsigned char byte;
        while (read(&byte,1) == 1 && byte != '\n')
            if (byte != '\r') line.push_back(static_cast<char>(byte));
        return line;
    }

    std::string get_as_text(bool skipCR = false) {
        const auto position = get_position();
        const auto size = get_length();
        if (!is_open() || position < 0 || size <= 0 || static_cast<unsigned long>(size) > variant_file::maxBytes)
            return {};
        seek(0);
        std::string text(static_cast<std::size_t>(size), '\0');
        text.resize(read(text.data(), text.size()));
        seek(position);
        if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
        if (skipCR) std::erase(text, '\r');
        return text;
    }

    bool store_var(const Variant& value, bool fullObjects = false) const {
        if (fullObjects || !is_open()) return false;
        std::vector<uint8_t> bytes;
        if (!variant_file::encodeValue(value, bytes, 0)) return false;
        return store_32(static_cast<uint32_t>(bytes.size())) && write(bytes.data(), bytes.size());
    }

    Variant get_var(bool allowObjects = false) const {
        if (allowObjects || !is_open()) return {};
        const auto size = get_32();
        const auto remaining = get_length() - get_position();
        if (size < 4 || size > variant_file::maxBytes || remaining < 0 ||
                size > static_cast<unsigned long>(remaining)) return {};
        std::vector<uint8_t> bytes(size);
        if (read(bytes.data(), size) != size) return {};
        variant_file::Reader reader(bytes);
        Variant value;
        if (!reader.decode(value) || !reader.empty()) return {};
        return value;
    }
};

class DirAccess {
    std::string directory_;
    std::string virtualPath_;
    GdArray<std::string> listing_;
    size_t listingIndex_=0;

    explicit DirAccess(std::string directory, std::string virtualPath)
        : directory_(std::move(directory)), virtualPath_(std::move(virtualPath)) {}
    std::string child(const std::string& name, bool write = false) const {
        return godot_files::path(virtualPath_ + '/' + name, write);
    }

    GdArray<std::string> members(bool directories) const {
        GdArray<std::string> result;
        auto* dir = ::opendir(directory_.c_str());
        while (dir) {
            const auto* entry=::readdir(dir);if(!entry)break;
            std::string name(entry->d_name);
            if (name == "." || name == ".." || name.ends_with(".openbr.tmp") || name.ends_with(".openbr.bak")) continue;
            if (godot_files::exists(child(name), directories)) result.push_back(std::move(name));
        }
        if(dir)::closedir(dir);
        if(!directories)for(auto& name:deferred_files::cachedFiles(directory_))result.push_back(std::move(name));
        std::sort(result.begin(), result.end());
        static_cast<std::vector<std::string>&>(result).erase(std::unique(result.begin(),result.end()),result.end());
        return result;
    }

public:
    DirAccess(const DirAccess&) = delete;
    DirAccess& operator=(const DirAccess&) = delete;
    ~DirAccess() { list_dir_end(); }

    static std::shared_ptr<DirAccess> open(const std::string& path) {
        const auto resolved = godot_files::path(path);
        if (!godot_files::exists(resolved, true)) return {};
        return std::shared_ptr<DirAccess>(new DirAccess(resolved, path));
    }

    static bool dir_exists_absolute(const std::string& path) { return FileAccess::dir_exists(path); }
    static int remove_absolute(const std::string& path) { return godot_files::removePath(godot_files::path(path, true)); }
    static int make_dir_absolute(const std::string& path) {
        const auto resolved = godot_files::path(path, true);
        return !resolved.empty() && ::mkdir(resolved.c_str(), 0777) == 0 ? 0 : 1;
    }
    bool dir_exists(const std::string& name) const { return godot_files::exists(child(name), true); }
    bool file_exists(const std::string& name) const { return godot_files::exists(child(name), false); }
    int make_dir(const std::string& name) const { return make_dir_absolute(child(name, true)); }
    int make_dir_recursive(const std::string& name) const { return godot_files::makeDirectories(child(name, true)) ? 0 : 1; }
    int remove(const std::string& name) const { return godot_files::removePath(child(name, true)); }
    int rename(const std::string& from, const std::string& to) const {
        const auto oldName = child(from, true);
        const auto newName = child(to, true);
        if(virtualPath_.compare(0,7,"user://")==0) {
            auto snapshot=deferred_files::read(oldName);if(!snapshot)return 1;
            return deferred_files::put(newName,std::move(snapshot)) && deferred_files::remove(oldName) ? 0:1;
        }
        return !oldName.empty() && !newName.empty() && std::rename(oldName.c_str(), newName.c_str()) == 0 ? 0 : 1;
    }

    GdArray<std::string> get_files() const { return members(false); }
    GdArray<std::string> get_directories() const { return members(true); }
    int list_dir_begin() {
        list_dir_end();
        listing_=members(false);for(auto& name:members(true))listing_.push_back(name);
        return 0;
    }
    std::string get_next() {
        if(listingIndex_<listing_.size())return listing_[listingIndex_++];
        return {};
    }
    void list_dir_end() { listing_.clear();listingIndex_=0; }
};
