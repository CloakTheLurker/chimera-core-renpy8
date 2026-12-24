/* Minimal OpenGL types for the generated Ren'Py GL bridge guest wrappers.
 * Only the types the wrappers name are needed; the calls themselves go to
 * Chimera's host GL context through chimera_gl_lookup(). */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define GLAD_API_PTR

typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef signed char GLbyte;
typedef short GLshort;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLubyte;
typedef unsigned short GLushort;
typedef unsigned int GLuint;
typedef float GLfloat;
typedef float GLclampf;
typedef double GLdouble;
typedef double GLclampd;
typedef char GLchar;
typedef ptrdiff_t GLintptr;
typedef ptrdiff_t GLsizeiptr;
typedef int64_t GLint64;
typedef uint64_t GLuint64;
typedef void GLvoid;

#define GL_MAP_WRITE_BIT            0x0002
#define GL_MAP_PERSISTENT_BIT       0x0040
#define GL_MAP_FLUSH_EXPLICIT_BIT   0x0010
#define GL_MAP_COHERENT_BIT         0x0080
