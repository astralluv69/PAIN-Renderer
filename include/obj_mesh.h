#ifndef OBJ_MESH_CLASS_H
#define OBJ_MESH_CLASS_H

#include <string>

#include "vao.h"
#include "vbo.h"
#include "ebo.h"
#include "camera.h"
#include "obj_loader.h"
#include "stl_loader.h"
#include "3mf_loader.h"
#include "reconstructor.hpp"

class ObjMesh {
    public:
        std::string fileType;
        std::vector <ObjVertex> meshVertices;
        std::vector <GLuint> meshIndices;
        bool generatedModel = false;
        
        VAO meshVAO;
        VBO meshVBO = VBO(meshVertices);
        EBO meshEBO = EBO(meshIndices);

        ObjMesh(const char* filepath, bool& willClip);
        ObjMesh(const std::vector<std::string>& filepaths);

        void Draw(Shader& shader, Camera& camera, glm::mat4 model);
        void DrawWireframe(Shader& shader, Camera& camera, glm::mat4 model);
        void Delete();
};

#endif