#pragma once
#include <cstdint>
// Public, implementation-independent archive-provider protocol. MIT licensed.
namespace ResourceWire {
constexpr std::uint32_t Magic=0x3153524b; // KRS1
enum Operation:std::uint32_t { Reset=1,MountRange=2,Probe=3,Read=4,FinishMounts=5,MountMemory=6 };
enum Status:std::uint32_t { Missing=0,Found=1,Invalid=2 };
#pragma pack(push,1)
struct Request {std::uint32_t Magic,Operation,Bytes;};
struct Response {std::uint32_t Magic,Status,Flags;std::uint64_t Bytes;};
struct Range {std::uint64_t Offset,Bytes;std::uint32_t ID;};
#pragma pack(pop)
constexpr std::uint32_t PreferRoot=1;
// FinishMounts only: this snapshot has no readable packages.
constexpr std::uint32_t NoMountedPackages=2;
constexpr std::uint32_t MaximumControl=16*1024*1024;
}
