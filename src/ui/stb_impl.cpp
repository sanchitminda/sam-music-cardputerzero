// Single translation unit that compiles the stb_image implementation.
// Only JPEG and PNG are needed for embedded album art.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "stb_image.h"
