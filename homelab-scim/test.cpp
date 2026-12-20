#include <cassert>
#include <nlohmann/json.hpp>
#include <filesystem>
#include <iostream>
#include <unistd.h>

using namespace std;
using J=nlohmann::json;
pair<int,string> directory_request(const string&,const string&,const string&,const map<string,string>&,const string&);
int main() {
    char temp[]="/tmp/scim-test-XXXXXX";
    if(!mkdtemp(temp))return 1;
    auto call=[&](int status,string method,string path,string body="",map<string,string> query={}){
        auto [code,out]=directory_request(temp,method,path,query,body);
        if(code!=status)throw runtime_error(method+" "+path+": "+to_string(code));
        return J::parse(out);
    };
    string user=call(201,"POST","Users",R"({"externalId":"sub","userName":"alice"})")["id"];
    call(409,"POST","Users",R"({"externalId":"sub","userName":"new"})");
    call(409,"PUT","Users/"+user,R"({"externalId":"other","userName":"alice"})");
    call(400,"POST","Users",R"({"externalId":"bad","userName":"bob","password":"no"})");
    string group=call(201,"POST","Groups",R"({"externalId":"g","displayName":"team"})")["id"];
    string add=R"({"Operations":[{"op":"add","path":"members","value":[{"value":")"+user+R"("}]}]})";
    for(int i=0;i<2;++i)assert(call(200,"PATCH","Groups/"+group,add)["members"].size()==1);
    string remove=R"({"Operations":[{"op":"remove","path":"members[value eq \")"+user+R"(\"]"}]})";
    assert(call(200,"PATCH","Groups/"+group,remove)["members"].empty());
    call(200,"PATCH","Groups/"+group,add);
    call(400,"PATCH","Users/"+user,R"({"Operations":[{"op":"replace","path":"active","value":false},{"op":"replace","path":"roles","value":["admin"]}]})");
    assert(call(200,"GET","Users/"+user)["active"]==true);
    call(200,"PATCH","Users/"+user,R"({"Operations":[{"op":"replace","path":"name.givenName","value":"A"},{"op":"replace","path":"emails[primary eq true].value","value":"a@example.org"},{"op":"replace","path":"active","value":false}]})");
    auto rows=call(200,"GET","Users","",{{"filter","externalId eq \"sub\""}});
    assert(rows["totalResults"]==1&&rows["Resources"][0]["active"]==false);
    call(204,"DELETE","Users/"+user);
    assert(call(200,"GET","Groups/"+group)["members"].empty());
    call(204,"DELETE","Groups/"+group);
    filesystem::remove_all(temp);
    cout<<"SCIM model tests passed"<<endl;
}
