#include "nexa/config.hpp"
#include <charconv>
#include <cstdint>
#include <fstream>
#include <stdexcept>
namespace nexa {
namespace {
constexpr std::size_t MaxDiskBytes = 128U * 1024U * 1024U;
std::size_t parseSize(const std::string& value, const char* field) {
 if(value.empty()) throw std::runtime_error(std::string("Invalid config field: ")+field);
 std::size_t parsed{}; const auto result=std::from_chars(value.data(),value.data()+value.size(),parsed);
 if(result.ec!=std::errc{}||result.ptr!=value.data()+value.size()) throw std::runtime_error(std::string("Invalid config integer: ")+field);
 return parsed;
}
std::string valueFor(const std::string& text,const std::string& key) {
 const char q=char(34); const auto k=text.find(q+key+q); if(k==std::string::npos)return {};
 const auto colon=text.find(':',k);if(colon==std::string::npos)return {};
 auto start=text.find_first_not_of(" \t\r\n",colon+1);if(start==std::string::npos)return {};
 if(text[start]!=q) { auto end=text.find_first_of(",} \t\r\n",start);return text.substr(start,end==std::string::npos?text.size()-start:end-start); }
 std::string result; bool escaped=false;
 auto appendUtf8=[&](std::uint32_t cp) {
  if(cp<=0x7f) result.push_back(static_cast<char>(cp));
  else if(cp<=0x7ff) { result.push_back(static_cast<char>(0xc0|(cp>>6))); result.push_back(static_cast<char>(0x80|(cp&0x3f))); }
  else if(cp<=0xffff) { result.push_back(static_cast<char>(0xe0|(cp>>12))); result.push_back(static_cast<char>(0x80|((cp>>6)&0x3f))); result.push_back(static_cast<char>(0x80|(cp&0x3f))); }
  else { result.push_back(static_cast<char>(0xf0|(cp>>18))); result.push_back(static_cast<char>(0x80|((cp>>12)&0x3f))); result.push_back(static_cast<char>(0x80|((cp>>6)&0x3f))); result.push_back(static_cast<char>(0x80|(cp&0x3f))); }
 };
 auto hex4=[&](std::size_t& pos)->std::uint32_t {
  if(text.size()-pos<4) throw std::runtime_error("Incomplete JSON unicode escape");
  std::uint32_t cp=0;
  for(int j=0;j<4;++j) { char h=text[++pos]; unsigned v=h>='0'&&h<='9'?unsigned(h-'0'):h>='a'&&h<='f'?unsigned(h-'a'+10):h>='A'&&h<='F'?unsigned(h-'A'+10):16U; if(v>15) throw std::runtime_error("Invalid JSON unicode escape"); cp=(cp<<4)|v; }
  return cp;
 };
 for(std::size_t i=start+1;i<text.size();++i) {
  const unsigned char c=static_cast<unsigned char>(text[i]);
  if(escaped) {
   switch(c) {
    case '"': case '\\': case '/': result.push_back(static_cast<char>(c)); break;
    case 'b': result.push_back('\b'); break; case 'f': result.push_back('\f'); break;
    case 'n': result.push_back('\n'); break; case 'r': result.push_back('\r'); break; case 't': result.push_back('\t'); break;
    case 'u': {
     auto cp=hex4(i);
     if(cp>=0xd800&&cp<=0xdbff) {
      if(text.size()-i<6||text[i+1]!='\\'||text[i+2]!='u') throw std::runtime_error("Missing JSON low surrogate");
      i+=2; const auto low=hex4(i); if(low<0xdc00||low>0xdfff) throw std::runtime_error("Invalid JSON low surrogate");
      cp=0x10000+((cp-0xd800)<<10)+(low-0xdc00);
     } else if(cp>=0xdc00&&cp<=0xdfff) throw std::runtime_error("Unexpected JSON low surrogate");
     appendUtf8(cp); break;
    }
    default: throw std::runtime_error("Invalid config JSON string escape");
   }
   escaped=false; continue;
  }
  if(c=='\\') { escaped=true; continue; }
  if(c=='"') return result;
  if(c<0x20) throw std::runtime_error("Invalid config JSON control character");
  result.push_back(static_cast<char>(c));
 }
 throw std::runtime_error("Unterminated config JSON string");
}
std::string escapeJson(const std::string& value) {
 std::string out;
 for(unsigned char c:value) {
  switch(c) {
   case '"': out += "\\\""; break;
   case '\\': out += "\\\\"; break;
   case '\b': out += "\\b"; break; case '\f': out += "\\f"; break;
   case '\n': out += "\\n"; break; case '\r': out += "\\r"; break; case '\t': out += "\\t"; break;
   default:
    if(c<0x20) { constexpr char hex[]="0123456789abcdef"; out += "\\u00"; out.push_back(hex[c>>4]); out.push_back(hex[c&15]); }
    else out.push_back(static_cast<char>(c));
  }
 }
 return out;
}
} // namespace

MachineConfig MachineConfig::load(const std::string& path) {
 std::ifstream in(path);if(!in)throw std::runtime_error("Cannot open config: "+path);
 std::string text((std::istreambuf_iterator<char>(in)),{});MachineConfig c;
 auto n=valueFor(text,"name");if(!n.empty())c.name=n;
 auto d=valueFor(text,"disk_path");if(!d.empty())c.diskPath=d;
 auto r=valueFor(text,"ram_bytes");if(!r.empty())c.ramBytes=parseSize(r,"ram_bytes");
 auto s=valueFor(text,"disk_bytes");if(!s.empty())c.diskBytes=parseSize(s,"disk_bytes");
 if(c.ramBytes==0||c.ramBytes>65536||c.diskBytes==0||c.diskBytes>MaxDiskBytes)throw std::runtime_error("Invalid config sizes");
 return c;
}
void MachineConfig::save(const std::string& path)const {
 if(name.empty()||diskPath.empty()||ramBytes==0||ramBytes>65536||diskBytes==0||diskBytes>MaxDiskBytes) throw std::invalid_argument("Invalid config values");
 std::ofstream out(path,std::ios::binary|std::ios::trunc);if(!out)throw std::runtime_error("Cannot write config: "+path);
 out<<"{\n  \"name\": \""<<escapeJson(name)<<"\",\n"
    <<"  \"ram_bytes\": "<<ramBytes<<",\n"
    <<"  \"disk_path\": \""<<escapeJson(diskPath)<<"\",\n"
    <<"  \"disk_bytes\": "<<diskBytes<<"\n}\n";
 if(!out)throw std::runtime_error("Failed writing config: "+path);
}
}
