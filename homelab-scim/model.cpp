#include <filesystem>
#include <nlohmann/json.hpp>
#include <sys/random.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <fstream>
#include <mutex>
#include <regex>
#include <set>

using namespace std;
using J=nlohmann::json;
namespace {
const string scimMessages="urn:ietf:params:scim:api:messages:2.0:";
const string core="urn:ietf:params:scim:schemas:core:2.0:";
const regex filter(R"((userName|displayName|externalId|id) eq (".*"))");
const regex removal(R"SCIM(members\[value eq "([0-9a-f]+)"\])SCIM");
mutex transaction;
string lower(string text) {
    for(char& c:text) c=static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return text;
}
string identifier() {
    unsigned char bytes[16];
    if(getrandom(bytes,sizeof(bytes),0)!=sizeof(bytes))throw 503;
    string result;
    for(auto b:bytes) {
        constexpr char digits[]="0123456789abcdef";
        result+=digits[b>>4]; result+=digits[b&15];
    }
    return result;
}
void store(const string& path,const J& data) {
    const string temp=path+"."+identifier();
    string payload=data.dump();
    int file=open(temp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
    if(file<0)throw 503;
    bool ok=write(file,payload.data(),payload.size())==static_cast<ssize_t>(payload.size())&&fsync(file)==0;
    if(close(file)!=0||!ok||rename(temp.c_str(),path.c_str())!=0) {
        unlink(temp.c_str()); throw 503;
    }
    int parent=open(filesystem::path(path).parent_path().c_str(),O_DIRECTORY|O_RDONLY|O_CLOEXEC);
    if(parent>=0){fsync(parent);close(parent);}
}
J load(const string& path) {
    struct stat st{};
    if(lstat(path.c_str(),&st)!=0) {
        if(errno==ENOENT)return J{{"Users",J::array()},{"Groups",J::array()}};
        throw 503;
    }
    if(!S_ISREG(st.st_mode))throw 503;
    J data=J::parse(ifstream(path),nullptr,false);
    if(!data.is_object()||!data["Users"].is_array()||!data["Groups"].is_array())throw 503;
    return data;
}
auto lookup(J& rows,const string& id) {
    return find_if(rows.begin(),rows.end(),[&](const J& row){return row.at("id")==id;});
}
void remove_member(J& row,const string& id) {
    auto& ms=row["members"];
    ms.erase(remove_if(ms.begin(),ms.end(),[&](const J& item){return item.at("value")==id;}),ms.end());
}
void patch(J& r,bool group,const string& op,const string& key,const J& v) {
    if(op=="remove"&&group) {
        smatch m;
        if(key=="members")r["members"]=J::array();
        else if(regex_match(key,m,removal))remove_member(r,m[1].str());
        else throw 400;
        return;
    }
    if((op!="add"&&op!="replace")||v.is_null())throw 400;
    if(key=="externalId"){if(r.at(key)!=v)throw 409;return;}
    if(group) {
        if(key=="displayName")r[key]=v;
        else if(key=="members"&&v.is_array()) {
            if(op=="replace")r[key]=v;
            else for(const auto& item:v)r[key].push_back(item);
        } else throw 400;
        return;
    }
    if(key=="emails[primary eq true].value"&&v.is_string()){
        r["emails"]=J::array();
        if(v!="")r["emails"].push_back({{"primary",true},{"value",v}});
    } else if(key=="name.givenName"||key=="name.familyName")r["name"][key.substr(5)]=v;
    else if(key=="name"||key=="emails"||key=="userName"||key=="active"||key=="displayName")r[key]=v;
    else throw 400;
}
void validate(J& s,const string& kind,J& row) {
    const string field=kind=="Groups"?"displayName":"userName";
    for(string key:{field,string("externalId")}) {
        const auto v=row.at(key).get<string>();
        if(v.size()>256||v.find_first_not_of(" \r\t\n")==string::npos)throw 400;
    }
    for(const J& other:s.at(kind)) {
        if(other.at("id")!=row.at("id")&&(row.at("externalId")==other.at("externalId")||
            lower(row.at(field))==lower(other.at(field))))throw 409;
    }
    if(kind=="Users") {
        if(!row.at("active").is_boolean())throw 400;
        if(row.contains("emails")){
            if(!row["emails"].is_array())throw 400;
            for(auto& mail:row["emails"]) {
                string value=mail.at("value");
                mail={{"value",value},{"primary",mail.value("primary",false)}};
            }
        }
        if(row.contains("name")) {
            const auto n=row.at("name");
            row["name"]={{"givenName",n.value("givenName","")},{"familyName",n.value("familyName","")}};
        }
        return;
    }
    if(!row.at("members").is_array())throw 400;
    set<string> seen; J members=J::array();
    for(const auto& m:row.at("members")){
        string id=m.at("value");
        if(lookup(s["Users"],id)==s["Users"].end())throw 400;
        if(seen.insert(id).second)members.push_back({{"value",id}});
    }
    row["members"]=members;
}
size_t number(const map<string,string>& q,const string& key,size_t fallback){
    if(!q.count(key))return fallback;
    const string& v=q.at(key);
    if(v.empty()||v.size()>9||v.find_first_not_of("0123456789")!=string::npos)throw 400;
    return stoul(v);
}
pair<int,J> execute(J& s,const string& method,string path,const map<string,string>& q,const string& raw) {
    if(!path.empty()&&path.back()=='/')path.pop_back();
    if(method=="GET"&&path=="ServiceProviderConfig"){
        J config={{"schemas",J::array({core+path})},{"patch",{{"supported",true}}},
                  {"filter",{{"supported",true},{"maxResults",200}}},
                  {"authenticationSchemes",J::array({J{{"type","oauthbearertoken"},{"name","Bearer"},{"description","Provisioning credential"}}})}};
        for(string k:{"bulk","changePassword","sort","etag"})config[k]={{"supported",false}};
        return {200,config};
    }
    auto sep=path.find('/');
    string kind=path.substr(0,sep),id=sep==string::npos?"":path.substr(sep+1);
    bool group=kind=="Groups";
    if(!group&&kind!="Users")throw 404;
    auto& rows=s.at(kind);
    auto current=lookup(rows,id);
    bool exists=current!=rows.end();
    if(!id.empty()&&!exists)throw 404;
    if(method=="GET"){
        if(exists)return {200,*current};
        string field,value;
        if(q.count("filter")){
            smatch m;
            const auto& expr=q.at("filter");
            if(expr.size()>1024||!regex_match(expr,m,filter))throw 400;
            field=m[1].str();value=J::parse(m[2].str()).get<string>();
        }
        size_t start=number(q,"startIndex",1),count=min<size_t>(200,number(q,"count",100)),total=0;
        if(!start)throw 400;
        J page=J::array();
        for(const J& r:rows){
            if(!field.empty()&&r.value(field,"")!=value)continue;
            if(++total>=start&&page.size()<count)page.push_back(r);
        }
        return {200,J{{"schemas",J::array({scimMessages+"ListResponse"})},{"Resources",page},
            {"totalResults",total},{"itemsPerPage",page.size()},{"startIndex",start}}};
    }
    if(method=="DELETE"&&exists){
        if(!group)for(auto& g:s.at("Groups"))remove_member(g,id);
        rows.erase(current);
        return {204,nullptr};
    }
    if(!(exists?(method=="PUT"||method=="PATCH"):method=="POST"))throw 405;
    J input=J::parse(raw);
    if(!input.is_object())throw 400;
    J r;
    if(method=="PATCH"){
        r=*current;
        const auto& ops=input.at("Operations");
        if(!ops.is_array()||ops.empty())throw 400;
        for(const J& action:ops){
            string op=lower(action.at("op")),key=action.value("path","");
            auto v=action.value("value",J(nullptr));
            if(key.empty()){
                if(!v.is_object()||v.empty()||op=="remove")throw 400;
                for(auto& p:v.items())patch(r,group,op,p.key(),p.value());
            }else patch(r,group,op,key,v);
        }
    }else{
        r={{"id",exists?id:identifier()},{"schemas",J::array({core+(group?"Group":"User")})},
           {"externalId",exists?current->at("externalId"):input.at("externalId")}};
        if(group)r["members"]=J::array();
        else r["active"]=exists?current->at("active"):J(true);
        for(auto& p:input.items()){
            auto k=p.key();
            if(k=="id"||k=="schemas"||k=="meta"||k=="groups")continue;
            patch(r,group,"replace",k,p.value());
        }
    }
    validate(s,kind,r);
    if(exists)*current=r;else rows.push_back(r);
    return {exists?200:201,r};
}
}
pair<int,string> directory_request(const string& root,const string& method,const string& path,const map<string,string>& query,const string& body){
    lock_guard<mutex> guard(transaction);
    int error=500;
    try{
        const string file=root+"/identities.json";
        J s=load(file);
        auto result=execute(s,method,path,query,body);
        if(method!="GET")store(file,s);
        return {result.first,result.second.dump()};
    }catch(int status){error=status;}
     catch(const J::exception&){error=400;}
     catch(...){error=503;}
    return {error,J{{"schemas",J::array({scimMessages+"Error"})},{"status",to_string(error)}}.dump()};
}
