"use strict";
const $ = id => document.getElementById(id);
let key="",revision="",timer,fields=[];
const tips={
 Radarr:"Use a movie root with copy imports.",Sonarr:"Use a series root with copy imports.",
 Lidarr:"Use a music root with copy imports.",Readarr:"Use a book root with copy imports.",
 Bazarr:"Use the absolute custom subtitle folder.",jellyfin:"Add the directory to a library. Use read-only mode for an existing media prefix.",
 qBittorrent:"Use a local incomplete directory and this final save path for automatic relocation, or reverse them.",
 sabnzbd:"Keep the completed folder local for temporary processing. Successful jobs publish to this prefix automatically.",
 Ombi:"Use this directory for --storage with OMBI_SQLITE_PATH pointing at a separate local directory. Keep the prefix private."
};
function add(group,id,label,type="text",hint=""){
 const box=document.createElement("div"),caption=document.createElement("label");
 const input=document.createElement(type==="json"?"textarea":"input");
 input.id=id;input.autocomplete="off";input.spellcheck=false;input.placeholder=hint;
 if(type!=="json")input.type=type;
 caption.textContent=label;caption.append(input);box.append(caption);
 if(type==="password"){
  const clear=document.createElement("label"),check=document.createElement("input");
  check.type="checkbox";check.id="clear"+id;clear.append(check," Clear saved value");box.append(clear);
 }
 $(group).append(box);fields.push(input);
}
function build(app){
 $("app").textContent=app+" / ADMINISTRATION";$("tip").textContent=tips[app];
 fields.push($("Mode"));
 for(const args of [["Bucket","Bucket"],["Prefix","Dedicated prefix","text","media/music"],["Region","Region","text","us-east-1"],["Endpoint","Endpoint · blank for AWS","text","https://s3.example.net"],["Access","Access key ID"],["Secret","Secret access key","password"],["Session","Session token · optional","password"],["PathStyle","Force path-style requests","checkbox"]])add("storage",...args);
 for(const args of [["RESOURCE","Public application URL"],["ISSUER","Issuer"],["TOKEN_URL","Token endpoint"],["INTROSPECTION_URL","Introspection endpoint"],["CLIENT_ID","Service client ID"],["CLIENT_SECRET","Service client secret","password"],["SCOPE","Required API scope"],["ALLOWED_CLIENTS","Allowed client IDs"]])add("service",...args);
 if(!["qBittorrent","sabnzbd","jellyfin"].includes(app))add("service","TARGETS","Outbound targets and scopes","json",'{"https://server.example":"server.api"}');
 if(["Radarr","Sonarr","Bazarr"].includes(app)){
 $("loginHelp").textContent=app==="Bazarr"?"Use Settings → Authentication → OIDC for interactive login.":"Use Settings → General → Security → OpenID Connect for interactive login.";
 return;
 }
 $("loginHelp").textContent="Uses the public application URL and issuer above. Register the application URL followed by /oauth/callback.";
 add("login","LOGIN_ID","Browser client ID");add("login","LOGIN_SECRET","Browser secret","password");
 if(app==="jellyfin"){
 $("scimPanel").hidden=false;fields.push($("SCIM_MODE"));
 for(const args of [["SCIM_PROVISIONING_TOKEN","Inbound provisioning token","password"],["SCIM_DIRECTORY","Upstream directory URL"],["SCIM_DIRECTORY_TOKEN","Directory read token","password"],["SCIM_SCOPE","Directory OAuth scope"],["SCIM_PAGE","Page size","number","100"],["SCIM_FILTER","Directory filter"],["SCIM_GROUPS","Import groups","checkbox"],["SCIM_ISSUER","Trusted login issuer · optional"],["SCIM_EXTERNAL","Use externalId for directory login bindings","checkbox"]])add("scim",...args);
 $("loginHelp").textContent="Use the Jellyfin server registration and platform IDs. Clear the server ID to return to the server configuration file.";
 add("login","JELLY_CLIENTS","Platform clients","json",'{"web":"web-client"}');
 add("login","JELLY_USERS","Subject bindings","json",'[{"Subject":"subject","UserId":"uuid"}]');
 add("login","JELLY_SCOPE","Login scopes","text","openid jellyfin");return;
 }
 add("login","SUBJECT","Allowed subject");
 if(app==="Ombi")add("login","USER_ID","Local user ID");
 if(["qBittorrent","sabnzbd"].includes(app)){add("login","AUTHORIZE_URL","Authorization endpoint");add("login","USERINFO_URL","UserInfo endpoint")}
}
function modeView(){
 const primary=$("Mode").value.startsWith("primary");
 $("legacy").hidden=primary;$("primary").hidden=!primary;
 $("flush").hidden=!primary;
}
$("Mode").onchange=modeView;
function show(data){
 if(!fields.length)build(data.app);
 if(data.config){
 revision=data.revision;
 for(const el of fields){
 const val=data.config[el.id]||"";
 if(el.type==="password"){el.value="";el.placeholder=val?"Saved · leave blank to keep":"";$("clear"+el.id).checked=false}
 else if(el.type==="checkbox")el.checked=val==="yes";
 else el.value=val;
 }
 }
 modeView();
 $("path").textContent=data.path||(data.direct===undefined?"Local storage":"Unavailable");
 $("storeState").textContent=data.restart?"Restart required to apply storage settings.":data.direct===undefined?"":data.direct?"Direct SDK access ready":"SDK unavailable. Check storage settings.";

 $("storageError").textContent=data.lastError||"";
 $("status").textContent=data.status;

 $("entry").hidden=true;document.querySelector("main").hidden=false;
}
async function run(action){
 clearTimeout(timer);$("error").textContent="";
 try{
 if(!window.isSecureContext)throw Error("Use HTTPS or localhost to manage settings.");
 if(action==="load")key=$("key").value.trim();
 const config={};
 if(["save","test"].includes(action))for(const el of fields){
 config[el.id]=el.type==="checkbox"?(el.checked?"yes":""):el.value;
 if(el.type==="password"&&$("clear"+el.id).checked)config["clear"+el.id]="yes";
 }
 const payload=JSON.stringify({action,key,config,revision});
 const response=await fetch(location.pathname,{method:"POST",redirect:"error",headers:{"Content-Type":"application/x-www-form-urlencoded"},body:new URLSearchParams({payload}).toString()});
 if(!response.ok)throw Error("Request failed ("+response.status+"). Check your application login.");
 const data=await response.json();if(data.error)throw Error(data.error);
 $("key").value="";show(data);
 timer=setTimeout(()=>run("status"),data.running?1700:20000);
 }catch(e){$("error").textContent=e.message;$("error").scrollIntoView({block:"nearest"})}
}
$("unlock").onclick=()=>run("load");
$("key").onkeydown=e=>{if(e.key==="Enter")run("load")};
$("lock").onclick=()=>location.reload();
for(const action of ["test","save","flush"])$(action).onclick=()=>run(action);
