#include "ai_status.h"

namespace Ai {

const char* statusName(Status status) {
    switch (status) {
        case Status::Ok: return "ok";
        case Status::NoKey: return "no_key";
        case Status::Network: return "network";
        case Status::Timeout: return "timeout";
        case Status::Auth: return "auth";
        case Status::Balance: return "balance";
        case Status::BadRequest: return "bad_request";
        case Status::NotFound: return "not_found";
        case Status::RateLimit: return "rate_limit";
        case Status::Busy: return "busy";
        case Status::Server: return "server";
        case Status::Aborted: return "aborted";
        case Status::Truncated: return "truncated";
        case Status::Protocol: return "protocol";
        case Status::NoMemory: return "no_memory";
        default: return "internal";
    }
}

const char* statusUserText(Status status) {
    switch (status) {
        case Status::Ok: return "";
        case Status::NoKey: return "语音功能还没有开通，请家长在设置中配置 API Key";
        case Status::Network: return "网络不可用，可以用按键选择";
        case Status::Timeout: return "网络有点慢，请再说一次";
        case Status::Auth: return "API Key 无效，请家长重新配置";
        case Status::Balance: return "语音服务余额不足，请家长检查";
        case Status::BadRequest: return "没听懂，换个说法试试";
        case Status::NotFound: return "没有找到这个内容";
        case Status::RateLimit: return "请求太快了，请稍后再试";
        case Status::Busy: return "语音服务正忙，请稍后再试";
        case Status::Server: return "语音服务出错，请稍后再试";
        case Status::Aborted: return "已取消";
        case Status::Truncated: return "语音服务连接中断";
        case Status::Protocol: return "语音服务返回异常";
        case Status::NoMemory: return "内存不足，先播放本地内容吧";
        default: return "语音服务出错";
    }
}

Status statusFromHttp(int http_status) {
    switch (http_status) {
        case 400: return Status::BadRequest;
        case 401: return Status::Auth;
        case 402: return Status::Balance;
        case 404: return Status::NotFound;
        case 408: return Status::Timeout;
        case 413: return Status::BadRequest;
        case 422: return Status::BadRequest;
        case 429: return Status::RateLimit;
        case 500: return Status::Server;
        case 503: return Status::Busy;
        case 504: return Status::Timeout;
        default: break;
    }
    if (http_status >= 500) return Status::Server;
    if (http_status >= 400) return Status::BadRequest;
    return Status::Protocol;
}

bool statusRetryable(Status status) {
    return status == Status::RateLimit || status == Status::Busy || status == Status::Server ||
           status == Status::Timeout || status == Status::Network;
}

}  // namespace Ai
