#ifndef EMBEDDED_FILES_H
#define EMBEDDED_FILES_H

#include <cstddef>

#ifdef __cplusplus
extern "C" {
#endif

extern const unsigned char elementDefaultFrag[];
extern const size_t elementDefaultFragLen;

extern const unsigned char elementDefaultVert[];
extern const size_t elementDefaultVertLen;

extern const unsigned char objModelFrag[];
extern const size_t objModelFragLen;

extern const unsigned char objModelVert[];
extern const size_t objModelVertLen;

extern const unsigned char textFrag[];
extern const size_t textFragLen;

extern const unsigned char textVert[];
extern const size_t textVertLen;

extern const unsigned char defaultFont[];
extern const size_t defaultFontLen;

extern const unsigned char sortInitComp[];
extern const size_t sortInitCompLen;

extern const unsigned char sortStepComp[];
extern const size_t sortStepCompLen;

extern const unsigned char rasterGradComp[];
extern const size_t rasterGradCompLen;

extern const unsigned char smoothingComp[];
extern const size_t smoothingCompLen;

extern const unsigned char adamStepComp[];
extern const size_t adamStepCompLen;

extern const unsigned char normalsComp[];
extern const size_t normalsCompLen;

#ifdef __cplusplus
}
#endif

#endif