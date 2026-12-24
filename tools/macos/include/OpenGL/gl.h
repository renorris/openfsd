/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The OpenGL 1.1 that src/gui/backend_glfw.c draws with (see openfsd_apple.h). */
#ifndef __gl_h_ /* the name GLFW looks for */
#define __gl_h_

typedef unsigned int GLenum, GLbitfield, GLuint;
typedef unsigned char GLboolean, GLubyte;
typedef int GLint, GLsizei;
typedef float GLfloat, GLclampf;
typedef double GLdouble;
typedef void GLvoid;

#define GL_FALSE 0
#define GL_TRUE 1
#define GL_TRIANGLES 0x0004
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_BACK 0x0405
#define GL_CULL_FACE 0x0B44
#define GL_DEPTH_TEST 0x0B71
#define GL_BLEND 0x0BE2
#define GL_SCISSOR_TEST 0x0C11
#define GL_PACK_ALIGNMENT 0x0D05
#define GL_MAX_TEXTURE_SIZE 0x0D33
#define GL_TEXTURE_2D 0x0DE1
#define GL_UNSIGNED_BYTE 0x1401
#define GL_UNSIGNED_SHORT 0x1403
#define GL_UNSIGNED_INT 0x1405
#define GL_FLOAT 0x1406
#define GL_MODELVIEW 0x1700
#define GL_PROJECTION 0x1701
#define GL_RGBA 0x1908
#define GL_RENDERER 0x1F01
#define GL_LINEAR 0x2601
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TRANSFORM_BIT 0x00001000
#define GL_ENABLE_BIT 0x00002000
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_VERTEX_ARRAY 0x8074
#define GL_COLOR_ARRAY 0x8076
#define GL_TEXTURE_COORD_ARRAY 0x8078

void glBindTexture(GLenum target, GLuint texture);
void glBlendFunc(GLenum s, GLenum d);
void glClear(GLbitfield mask);
void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
void glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *p);
void glDeleteTextures(GLsizei n, const GLuint *t);
void glDisable(GLenum cap);
void glDisableClientState(GLenum array);
void glDrawElements(GLenum mode, GLsizei n, GLenum type, const GLvoid *p);
void glEnable(GLenum cap);
void glEnableClientState(GLenum array);
void glGenTextures(GLsizei n, GLuint *t);
void glGetIntegerv(GLenum name, GLint *v);
const GLubyte *glGetString(GLenum name);
void glLoadIdentity(void);
void glMatrixMode(GLenum mode);
void glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f);
void glPixelStorei(GLenum name, GLint v);
void glPopAttrib(void);
void glPopMatrix(void);
void glPushAttrib(GLbitfield mask);
void glPushMatrix(void);
void glReadBuffer(GLenum mode);
void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid *p);
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h);
void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *p);
void glTexImage2D(GLenum target, GLint level, GLint inner, GLsizei w, GLsizei h, GLint border, GLenum format,
                  GLenum type, const GLvoid *p);
void glTexParameteri(GLenum target, GLenum name, GLint v);
void glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *p);
void glViewport(GLint x, GLint y, GLsizei w, GLsizei h);

#endif
