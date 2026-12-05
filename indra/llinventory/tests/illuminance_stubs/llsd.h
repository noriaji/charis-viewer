// A small stand-in for LLSD (only what llskyilluminance.cpp uses), for llskyilluminance_test.cpp only.
#pragma once
#include <map>
#include <string>

class LLSD
{
public:
    typedef double Real;
    enum Type { TypeUndefined, TypeBoolean, TypeInteger, TypeReal, TypeMap, TypeString };
    typedef std::map<std::string, LLSD>::iterator map_iterator;

    LLSD() {}
    LLSD(bool b) : mType(TypeBoolean), mNum(b ? 1.0 : 0.0) {}
    LLSD(int i) : mType(TypeInteger), mNum(i) {}
    LLSD(double d) : mType(TypeReal), mNum(d) {}
    LLSD(const char* s) : mType(TypeString), mStr(s) {}

    static LLSD emptyMap() { LLSD m; m.mType = TypeMap; return m; }

    Type type() const { return mType; }
    bool isMap() const { return mType == TypeMap; }
    bool has(const std::string& k) const { return mType == TypeMap && mMap.count(k) > 0; }
    int size() const { return (int)mMap.size(); }
    double asReal() const { return mNum; }
    bool asBoolean() const { return mNum != 0.0; }

    LLSD& operator[](const char* k) { mType = TypeMap; return mMap[k]; }
    const LLSD& operator[](const char* k) const { static const LLSD none; auto it = mMap.find(k); return it == mMap.end() ? none : it->second; }
    void erase(const std::string& k) { mMap.erase(k); }
    map_iterator beginMap() { return mMap.begin(); }
    map_iterator endMap() { return mMap.end(); }

private:
    Type mType = TypeUndefined;
    double mNum = 0.0;
    std::string mStr;
    std::map<std::string, LLSD> mMap;
};
