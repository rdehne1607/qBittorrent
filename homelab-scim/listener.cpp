// This module runs in the host application. There is no HTTP proxy or shared user database.
#include <httplib.h>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace std;
pair<int,string> directory_request(const string&, const string&, const string&, const map<string,string>&, const string&);

static string setting(const char* name) {
    const char* raw = getenv(name);
    return raw ? raw : "";
}

static bool authorized(const string& got, const string& expected) {
    if (got.size()!=expected.size()) return false;
    volatile unsigned difference=0;
    for (size_t i=0;i<expected.size();++i) difference |= got[i]^expected[i];
    return difference==0;
}

static void start(const string& app, int port, const string& token) {
    if (app.empty() || app.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")!=string::npos || token.size()<32)
        throw runtime_error("Invalid provisioning settings");
    const string root=setting("SCIM_ROOT").empty()?"/config":setting("SCIM_ROOT");
    if(root.front()!='/') throw runtime_error("Absolute path required");
    const string path=root+"/.scim/"+app;
    filesystem::create_directories(path);
    filesystem::permissions(path,filesystem::perms::owner_all);
    const auto expected="Bearer "+token;
    auto server=make_shared<httplib::Server>();
    server->new_task_queue=[](){return new httplib::ThreadPool(2);};
    server->set_payload_max_length(524288);
    server->set_read_timeout(10,0);
    server->set_write_timeout(10,0);
    server->set_keep_alive_max_count(20);
    auto action=[expected,path](const httplib::Request& req,httplib::Response& res){
        res.set_header("Cache-Control","no-store");
        if (req.get_header_value_count("Authorization")!=1 || !authorized(req.get_header_value("Authorization"), expected)) {
            res.status=401;
            res.set_header("WWW-Authenticate","Bearer");
            res.set_content(R"({"schemas":["urn:ietf:params:scim:api:messages:2.0:Error"],"status":"401"})","application/scim+json");
            return;
        }
        map<string,string> query(req.params.begin(),req.params.end());
        const auto result=directory_request(path, req.method, req.path.substr(9), query, req.body);
        res.status=result.first;
        if (res.status!=204) res.set_content(result.second,"application/scim+json");
    };
    string pattern="/scim/v2/.*";
    server->Get(pattern,action).Post(pattern,action).Put(pattern,action).Patch(pattern,action).Delete(pattern,action);
    if (!server->bind_to_port("0.0.0.0",port)) throw runtime_error("SCIM listener unavailable");
    thread([server](){server->listen_after_bind();}).detach();
}

extern "C" __attribute__((visibility("default"))) int StartDirectory() {
    static once_flag once;
    static int result=1;
    call_once(once,[](){
        try {
            const auto app=setting("SCIM_APP");
            start(app,app=="readarr" ? 18787 : 8787,setting("SCIM_TOKEN"));
            if(app=="shoko" && !setting("SHOKARR_SCIM_TOKEN").empty())
                start("shokarr",8788,setting("SHOKARR_SCIM_TOKEN"));
            result=0;
        } catch (...) { fputs("SCIM initialization failed\n",stderr); }
    });
    return result;
}
