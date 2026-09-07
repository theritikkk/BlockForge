/**
 * @file version.h
 * @brief BlockForge engine versioning definitions.
 */

#ifndef BLOCKFORGE_VERSION_H
#define BLOCKFORGE_VERSION_H

#ifdef __cplusplus
extern "C" {
#endif

#define BLOCKFORGE_VERSION_MAJOR 0
#define BLOCKFORGE_VERSION_MINOR 1
#define BLOCKFORGE_VERSION_PATCH 0

#define BLOCKFORGE_VERSION_STRING "0.1.0"

/**
 * @brief Returns the human-readable version string for BlockForge.
 * @return Null-terminated version string.
 */
const char *bf_version_string(void);

#ifdef __cplusplus
}
#endif

#endif /* BLOCKFORGE_VERSION_H */
