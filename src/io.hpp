#pragma once

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>

#include <fcntl.h>
#include <unistd.h>

namespace backscroll {

[[noreturn]] inline void fail(const std::string& message) { throw std::runtime_error(message); }

[[noreturn]] inline void io_fail(const std::string& what) {
  throw std::runtime_error(what + ": " + std::strerror(errno));
}

class Fd {
 public:
  Fd() = default;
  explicit Fd(int fd) : fd_(fd) {}
  ~Fd() { close(); }

  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;

  Fd(Fd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
  Fd& operator=(Fd&& other) noexcept {
    if (this != &other) {
      close();
      fd_ = other.fd_;
      other.fd_ = -1;
    }
    return *this;
  }

  int get() const { return fd_; }
  explicit operator bool() const { return fd_ >= 0; }

  void reset(int fd) {
    close();
    fd_ = fd;
  }

  void close() {
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

 private:
  int fd_ = -1;
};

inline void write_full(int fd, const void* data, size_t size) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  size_t done = 0;
  while (done < size) {
    const ssize_t wrote = ::write(fd, bytes + done, size - done);
    if (wrote < 0) {
      if (errno == EINTR) {
        continue;
      }
      io_fail("write");
    }
    done += static_cast<size_t>(wrote);
  }
}

inline void pwrite_full(int fd, const void* data, size_t size, uint64_t offset) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  size_t done = 0;
  while (done < size) {
    const ssize_t wrote =
        ::pwrite(fd, bytes + done, size - done, static_cast<off_t>(offset + done));
    if (wrote < 0) {
      if (errno == EINTR) {
        continue;
      }
      io_fail("pwrite");
    }
    done += static_cast<size_t>(wrote);
  }
}

inline void pread_full(int fd, void* data, size_t size, uint64_t offset) {
  auto* bytes = static_cast<uint8_t*>(data);
  size_t done = 0;
  while (done < size) {
    const ssize_t got = ::pread(fd, bytes + done, size - done, static_cast<off_t>(offset + done));
    if (got < 0) {
      if (errno == EINTR) {
        continue;
      }
      io_fail("pread");
    }
    if (got == 0) {
      fail("short read");
    }
    done += static_cast<size_t>(got);
  }
}

inline void fsync_fd(int fd) {
  if (::fsync(fd) != 0) {
    io_fail("fsync");
  }
}

inline void sync_directory(const std::filesystem::path& directory) {
  const int fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY);
  if (fd < 0) {
    io_fail("open directory " + directory.string());
  }
  if (::fsync(fd) != 0) {
    const int saved = errno;
    ::close(fd);
    errno = saved;
    io_fail("fsync directory " + directory.string());
  }
  ::close(fd);
}

inline void write_file_atomic(const std::filesystem::path& directory, const std::string& name,
                              std::string_view bytes) {
  const auto temporary = directory / (name + ".tmp");
  const auto final_path = directory / name;
  const int raw = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (raw < 0) {
    io_fail("open " + temporary.string());
  }
  Fd fd(raw);
  write_full(fd.get(), bytes.data(), bytes.size());
  fsync_fd(fd.get());
  fd.close();
  std::filesystem::rename(temporary, final_path);
  sync_directory(directory);
}

}  // namespace backscroll
