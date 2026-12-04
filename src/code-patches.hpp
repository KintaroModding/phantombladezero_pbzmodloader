#pragma once
#include <cctype>
// Code patches of MODs. Some changes cannot be made from JavaScript, for example a constant in the game's machine code.
// A MOD may ship patches.txt next to its entry file. The loader reads it once, at game start, before the game's own
// code runs, and writes a MOD's patches only when every old byte matches the running game: all of them or none.
//
//   ; comment (also #)
//   [1795633005]                         one block per game build: the PE header's TimeDateStamp of PBZ.exe, decimal
//   0693d1f1 = 83 fd 05 -> 83 fd 0b      site: RVA in hex = old bytes -> new bytes (the same count, 1 to 32)
//
// A game build without a block, a site outside the game's code, or one old byte that differs: nothing of that MOD is
// written, and loader.log says why. The patches stay until the game ends: Alt+F5 neither removes nor repeats them.
struct CodePatch { size_t rva; Bytes old,now; };
struct CodePatchBlock { unsigned long stamp; std::vector<CodePatch> sites; };
constexpr size_t CODE_PATCH_FILE_LIMIT=64*1024, CODE_PATCH_SITE_LIMIT=256, CODE_PATCH_BYTES_LIMIT=32;

std::string hexNumber(U64 n) { std::ostringstream s; s<<"0x"<<std::hex<<n; return s.str(); }
static std::string patchTrim(const std::string& s) {
    auto a=s.find_first_not_of(" \t\r"), b=s.find_last_not_of(" \t\r");
    return a==std::string::npos?std::string():s.substr(a,b-a+1);
}
static Bytes patchBytes(const std::string& text,const std::string& where) {
    Bytes result; std::istringstream words(text); std::string word;
    while(words>>word) {
        if(word.size()!=2 || !std::isxdigit((unsigned char)word[0]) || !std::isxdigit((unsigned char)word[1]))
            throw std::runtime_error(where+": a byte must be two hex digits, not '"+word+"'");
        result.push_back((unsigned char)std::stoul(word,nullptr,16));
    }
    return result;
}
std::vector<CodePatchBlock> parseCodePatches(const std::string& text) {
    if(text.size()>CODE_PATCH_FILE_LIMIT) throw std::runtime_error("patches.txt is larger than 64 KiB");
    std::vector<CodePatchBlock> blocks; std::istringstream lines(text); std::string line; size_t number=0;
    while(std::getline(lines,line)) {
        ++number;
        const std::string where="line "+std::to_string(number);
        line=patchTrim(line.substr(0,line.find_first_of(";#")));
        if(number==1 && line.rfind("\xef\xbb\xbf",0)==0) line=patchTrim(line.substr(3));
        if(line.empty()) continue;
        if(line.front()=='[') {
            if(line.back()!=']' || line.size()<3 || line.size()>12 ||
               line.find_first_not_of("0123456789",1)!=line.size()-1) throw std::runtime_error(where+": a block is [time stamp], in decimal");
            unsigned long stamp=std::stoul(line.substr(1,line.size()-2));
            for(const auto& block:blocks) if(block.stamp==stamp) throw std::runtime_error(where+": a second block for "+std::to_string(stamp));
            blocks.push_back({stamp,{}});
            continue;
        }
        if(blocks.empty()) throw std::runtime_error(where+": a site before the first [time stamp]");
        auto equals=line.find('='), arrow=line.find("->");
        if(equals==std::string::npos || arrow==std::string::npos || arrow<equals) throw std::runtime_error(where+": a site is <rva> = <old bytes> -> <new bytes>");
        auto rvaText=patchTrim(line.substr(0,equals));
        if(rvaText.rfind("0x",0)==0 || rvaText.rfind("0X",0)==0) rvaText=rvaText.substr(2);
        if(rvaText.empty() || rvaText.size()>8 || rvaText.find_first_not_of("0123456789abcdefABCDEF")!=std::string::npos)
            throw std::runtime_error(where+": the RVA must be up to 8 hex digits");
        CodePatch site{std::stoul(rvaText,nullptr,16),patchBytes(line.substr(equals+1,arrow-equals-1),where),patchBytes(line.substr(arrow+2),where)};
        if(site.old.empty() || site.old.size()>CODE_PATCH_BYTES_LIMIT || site.old.size()!=site.now.size())
            throw std::runtime_error(where+": old and new bytes need the same count, 1 to 32");
        if(site.old==site.now) throw std::runtime_error(where+": the new bytes equal the old ones");
        auto& sites=blocks.back().sites;
        for(const auto& other:sites) if(site.rva<other.rva+other.old.size() && other.rva<site.rva+site.old.size())
            throw std::runtime_error(where+": the site overlaps another one");
        sites.push_back(std::move(site));
        if(sites.size()>CODE_PATCH_SITE_LIMIT) throw std::runtime_error(where+": more than 256 sites in one block");
    }
    for(const auto& block:blocks) if(block.sites.empty()) throw std::runtime_error("block "+std::to_string(block.stamp)+" has no site");
    return blocks;
}
// The image's own build: the PE header's TimeDateStamp.
unsigned long imageStamp(HANDLE p,U64 base) {
    IMAGE_DOS_HEADER dos{}; read(p,base,&dos,sizeof(dos));
    IMAGE_NT_HEADERS64 nt{}; read(p,base+dos.e_lfanew,&nt,sizeof(nt));
    return nt.FileHeader.TimeDateStamp;
}
// Checks every site, then writes them. Throws before any write when a site is outside the game's code or its bytes
// differ; a failed write puts back the sites written before it, then throws.
void writeCodePatches(HANDLE p,U64 base,const ImageView& image,const std::vector<CodePatch>& sites) {
    for(size_t i=0;i<sites.size();++i) {
        const auto& site=sites[i];
        const std::string name="site "+std::to_string(i+1)+" (rva "+hexNumber(site.rva)+")";
        if(!image.contains(site.rva,site.old.size(),IMAGE_SCN_MEM_EXECUTE)) throw std::runtime_error(name+" is outside the game's code");
        Bytes current(site.old.size()); read(p,base+site.rva,current.data(),current.size());
        if(current!=site.old) throw std::runtime_error(name+" differs: another game build, or another patch there");
    }
    size_t done=0;
    try { for(;done<sites.size();++done) patch(p,base+sites[done].rva,sites[done].now); }
    catch(...) {
        while(done--) try { patch(p,base+sites[done].rva,sites[done].old); } catch(...) {}
        throw;
    }
}
// Each enabled MOD's patches.txt, in the order of the MOD list. One MOD's failure does not stop the others.
void applyModCodePatches(HANDLE p,U64 base,const ImageView& image,const fs::path& root) {
    std::vector<ModEntry> mods;
    try { mods=modList(root,false); }
    catch(const std::exception& e) { log(std::string("code patches skipped: ")+e.what()); return; }
    const auto stamp=imageStamp(p,base);
    for(const auto& mod:mods) {
        if(!mod.enabled) continue;
        const auto file=(root/fs::u8path(mod.entry)).parent_path()/L"patches.txt";
        std::error_code missing;
        if(!fs::is_regular_file(file,missing)) continue;
        try {
            if(fs::file_size(file)>CODE_PATCH_FILE_LIMIT) throw std::runtime_error("patches.txt is larger than 64 KiB");
            std::ifstream in(file,std::ios::binary); std::ostringstream text; text<<in.rdbuf();
            if(!in && !in.eof()) throw std::runtime_error("patches.txt cannot be read");
            const auto blocks=parseCodePatches(text.str());
            const CodePatchBlock* chosen=nullptr;
            for(const auto& block:blocks) if(block.stamp==stamp) chosen=&block;
            if(!chosen) { log("code patches of "+mod.id+": none for this game build (time stamp "+std::to_string(stamp)+"); nothing written"); continue; }
            writeCodePatches(p,base,image,chosen->sites);
            log("code patches of "+mod.id+": written, sites="+std::to_string(chosen->sites.size())+" (time stamp "+std::to_string(stamp)+")");
        }
        catch(const std::exception& e) { log("code patches of "+mod.id+" refused: "+e.what()+"; nothing written"); }
    }
}
