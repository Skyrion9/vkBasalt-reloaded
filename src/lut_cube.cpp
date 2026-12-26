#include "lut_cube.hpp"

#include <math.h>

#include "logger.hpp"
#include "parse_float.hpp"

#include <cstddef>
#include <fstream>
#include <string>
#include <vector>
#include <cctype>
#include <algorithm> // Required for std::clamp

namespace vkBasalt
{
    // Initialize all primitive members to prevent undefined behavior
    LutCube::LutCube() :
        size(0), minX(0.0f), minY(0.0f), minZ(0.0f), maxX(1.0f), maxY(1.0f), maxZ(1.0f), currentX(0), currentY(0),
        currentZ(0)
    {
    }

    LutCube::LutCube(const std::string& file) : size(0)
    {
        std::ifstream cubeStream(file);
        if (!cubeStream.good()) {
            Logger::err("lut cube file does not exist");
            return;
        }

        std::string line;

        while (std::getline(cubeStream, line)) {
            parseLine(line);
        }

        // Missing colors would show as white areas, so better no LUT at all
        const size_t expected = static_cast<size_t>(size) * size * size;
        if (size > 0 && colorsRead < expected) {
            Logger::err(
                "Incomplete .cube file: " + std::to_string(colorsRead) + " colors, LUT_3D_SIZE " + std::to_string(size)
                + " needs " + std::to_string(expected));
            size = 0;
        }
    }

    void LutCube::parseLine(const std::string& inputLine)
    {
        std::string line = skipWhiteSpace(inputLine); // some programs indent the numbers
        if (line.length() == 0) return;
        if (line[0] == '#') return;

        if (line.find("LUT_3D_SIZE") != std::string::npos) {
            line = line.substr(line.find("LUT_3D_SIZE") + 11);
            line = skipWhiteSpace(line);
            try {
                size = std::stoi(line);
            } catch (...) {
                Logger::err("Malformed LUT_3D_SIZE value in .cube file");
                size = 0;
                return;
            }
            if (size <= 0 || size > 256) {
                Logger::err("Invalid LUT_3D_SIZE: " + std::to_string(size));
                size = 0;
                return;
            }
            colorCube = std::vector<unsigned char>(size * size * size * 4, 255);
            // Some files name the size after the colors
            const std::vector<std::string> waiting = std::move(colorsBeforeSize);
            colorsBeforeSize.clear();
            for (const std::string& color : waiting)
                parseLine(color);
            return;
        }
        if (line.find("DOMAIN_MIN") != std::string::npos) {
            line = line.substr(line.find("DOMAIN_MIN") + 10);
            if (!splitTripel(line, minX, minY, minZ)) Logger::warn("Malformed DOMAIN_MIN in .cube file");
            return;
        }
        if (line.find("DOMAIN_MAX") != std::string::npos) {
            line = line.substr(line.find("DOMAIN_MAX") + 10);
            if (!splitTripel(line, maxX, maxY, maxZ)) Logger::warn("Malformed DOMAIN_MAX in .cube file");
            return;
        }

        // Fixed: Recognize negative numbers, positive signs, and decimals
        if (!line.empty()
            && (std::isdigit(static_cast<unsigned char>(line[0])) || line[0] == '-' || line[0] == '+'
                || line[0] == '.')) {
            if (size == 0) {
                if (colorsBeforeSize.size() < 256 * 256 * 256) colorsBeforeSize.push_back(line);
                return;
            }
            float x = NAN, y = NAN, z = NAN;
            unsigned char outX = 0, outY = 0, outZ = 0;
            if (!splitTripel(line, x, y, z)) {
                Logger::warn("Skipping malformed line in .cube file: " + line);
                return;
            }
            clampTripel(x, y, z, outX, outY, outZ);
            colorsRead++;
            writeColor(currentX, currentY, currentZ, outX, outY, outZ);

            if (currentX != size - 1) {
                currentX++;
            } else if (currentY != size - 1) {
                currentY++;
                currentX = 0;
            } else if (currentZ != size - 1) {
                currentZ++;
                currentX = 0;
                currentY = 0;
            }
            return;
        }
    }

    std::string LutCube::skipWhiteSpace(const std::string& text)
    {
        size_t start = 0;
        while (start < text.size() && (text[start] == ' ' || text[start] == '\t')) {
            start++;
        }
        return text.substr(start);
    }

    // Returns false when the line does not hold three numbers.
    bool LutCube::splitTripel(std::string_view tripel, float& x, float& y, float& z)
    {
        return takeFloat(tripel, x) && takeFloat(tripel, y) && takeFloat(tripel, z);
    }

    // Fixed: Prevent divide-by-zero and use proper C++ casting and clamping
    void LutCube::clampTripel(float x, float y, float z, unsigned char& outX, unsigned char& outY, unsigned char& outZ)
    {
        float rangeX = maxX - minX;
        float rangeY = maxY - minY;
        float rangeZ = maxZ - minZ;

        // Prevent divide by zero if min == max
        if (rangeX == 0.0f) rangeX = 1.0f;
        if (rangeY == 0.0f) rangeY = 1.0f;
        if (rangeZ == 0.0f) rangeZ = 1.0f;

        outX = static_cast<unsigned char>(std::clamp(255.0f * ((x - minX) / rangeX) + 0.5f, 0.0f, 255.0f));
        outY = static_cast<unsigned char>(std::clamp(255.0f * ((y - minY) / rangeY) + 0.5f, 0.0f, 255.0f));
        outZ = static_cast<unsigned char>(std::clamp(255.0f * ((z - minZ) / rangeZ) + 0.5f, 0.0f, 255.0f));
    }

    // Fixed: Add bounds checking to prevent heap buffer overflow on malformed files
    void LutCube::writeColor(int x, int y, int z, unsigned char r, unsigned char g, unsigned char b)
    {
        static const int colorSize = 4; // 4 bytes per point in the cube, rgba
        int locationR              = (((z * size) + y) * size + x) * colorSize;

        if (locationR + 2 < static_cast<int>(colorCube.size())) {
            colorCube[locationR + 0] = r;
            colorCube[locationR + 1] = g;
            colorCube[locationR + 2] = b;
        }
    }
} // namespace vkBasalt
