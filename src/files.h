#pragma once
#include "util.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

// Files between this PC and the Mac, over Screen Sharing's own file messages (type 0x22).
struct TransferStatus { bool active = false, failed = false; std::wstring text; double fraction = 0; }; // the last one of a job has active = false
struct DownloadJob {
    std::vector<std::string> from; std::vector<std::wstring> to; // Mac paths, and what each becomes on this PC
    std::vector<std::wstring> got; // what arrived whole; read it once done
    std::atomic<bool> done{false};
};

class FileTransfers {
public:
    using Send = std::function<bool(Bytes)>; // waits for room on the connection; false once the session is over
    FileTransfers(Send send, std::function<void(const TransferStatus&)> report);
    ~FileTransfers();
    void upload(std::string macFolder, std::vector<std::wstring> paths);
    std::shared_ptr<DownloadJob> download(std::vector<std::string> macPaths, std::vector<std::wstring> to);
    void receive(Bytes body); // a 0x22 message after its length; waits while the disk is behind
    void cancel();            // the running copy and everything queued
    void stop();              // the session is over
    bool busy() const { return busy_; }
private:
    struct Job { std::string folder; std::vector<std::wstring> paths; std::shared_ptr<DownloadJob> down; };
    void loop();
    void runUpload(Job& j);
    void runDownload(DownloadJob& d);
    bool uploadOne(const std::string& folder, const std::wstring& path, std::wstring& why);
    bool downloadOne(const std::string& from, const std::wstring& to, std::wstring& why);
    bool next(Bytes& m, double wait);
    void begin();
    void put(Bytes b);
    void progress(const std::wstring& verb, const std::wstring& name, uint64_t at, uint64_t total);
    Send send_; std::function<void(const TransferStatus&)> report_;
    std::mutex m_; std::condition_variable cv_, room_;
    std::deque<Job> jobs_; std::deque<Bytes> inbox_; size_t inboxBytes_ = 0;
    std::atomic<bool> quit_{false}, cancel_{false}, busy_{false};
    uint32_t id_ = 0; bool open_ = false; // the transfer whose messages are wanted; guarded by m_
    size_t item_ = 0, items_ = 0, skipped_ = 0; double said_ = 0;
    std::thread thread_;
};

// The drag that offers PC files to the Mac (type 0x20). Only the names matter to it.
Bytes dragOffer(uint32_t token, const std::vector<std::wstring>& paths);
// The Mac paths in a drag's unpacked archive.
std::vector<std::string> dragPaths(const Bytes& archive);
// A Mac file name as Windows can store it, and the last part of a path.
std::wstring windowsName(const std::string& macName);
std::string macLeaf(const std::string& path);
void removeTree(const std::wstring& path); // deletes a folder this app made; links in it are not followed
