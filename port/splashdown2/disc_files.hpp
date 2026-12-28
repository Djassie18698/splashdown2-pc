#pragma once

#include <cstdint>
#include <string>

// The table of the disc's files the program carries (files.cpp), for the other native parts that read a whole file by themselves.
namespace sd2files {

struct Found {
    std::uint32_t lba = 0, size = 0;  // on the disc
    std::string path;                 // the same file in the folder of loose files, "" when the group "files" has none
    std::uint64_t start = 0;          // where it begins in `path`: 0, or its place when `path` is the whole disc image
};

// `name` as the game writes it ("AppStart\NTSC\Intro.PSS"), upper and lower case alike. False: not in the table.
bool find(const std::string &name, Found &out);

}
