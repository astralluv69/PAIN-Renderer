#ifndef SHADER_CLASS_H
#define SHADER_CLASS_H

#include <glad/glad.h>
#include <string>
#include <fstream>
#include <sstream>
#include <iostream>
#include <cerrno>
#include <vector>
#include <stdexcept>
#include <glm/glm.hpp>

std::string get_file_contents(const char* filename);

class Shader {
    public: 
        GLuint ID;
        
        Shader(const unsigned char* vertexFile, const unsigned char* fragmentFile);

        void Activate();
        void Deactivate();
        void Delete();
        void loadLightColorAndPos(glm::vec3 lightColor, glm::vec3 lightPos);
        static GLuint CreateComputeShaderProgram(std::string name, const unsigned char* computeFile) {
            GLuint computeShader = glCreateShader(GL_COMPUTE_SHADER);
            const GLchar* src = reinterpret_cast<const GLchar*>(computeFile);
            glShaderSource(computeShader, 1, &src, nullptr);
            glCompileShader(computeShader);

            GLint success;
            GLchar infoLog[2048];
            glGetShaderiv(computeShader, GL_COMPILE_STATUS, &success);
            if (success == GL_FALSE) {
                glGetShaderInfoLog(computeShader, 2048, NULL, infoLog);
                throw std::runtime_error("ERROR: Compute Shader (" + name + ") Failed To Compile: \n" + std::string(infoLog));
            }

            GLuint program = glCreateProgram();
            glAttachShader(program, computeShader);
            glLinkProgram(program);

            glGetProgramiv(program, GL_LINK_STATUS, &success);
            if (success == GL_FALSE) {
                glGetProgramInfoLog(program, 2048, NULL, infoLog);
                throw std::runtime_error("ERROR: Shader Linking Failed For " + name + "\n" + std::string(infoLog));
            }

            return program;
        }
};

#endif