#pragma once
#include <vector>
#include <string>
// Optional out-of-process archive provider; no decryption or reader keys here.
namespace ResourceProvider {
enum class Result {Missing,Found,Invalid};
Result Lookup(const char* logicalName,bool read,std::vector<unsigned char>& output);
void Reset();
}
