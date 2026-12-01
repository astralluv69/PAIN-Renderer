#pragma once

#include <stb_image.h>
#include <stb_image_write.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION

#include <glad/glad.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include <stdexcept>
#include <future>

#include "vbo.h"
#include "shader.h"
#include "embedded_files.h"

struct CameraView {
    glm::mat4 view_proj;
    std::vector<glm::vec4> target_rgba;
};

struct CameraViewSetup {
    const char* filepath;
    float azimuth_deg;
    float elevation_deg;
};

struct alignas(16) GPUVertex {
    glm::vec4 position;
    glm::vec4 normal;
    glm::vec4 color;
};

struct alignas(16) GPUGradient {
    glm::ivec4 d_pos;
    glm::ivec4 d_color;
};

struct alignas(16) AdamMoments {
    glm::vec4 m_pos;
    glm::vec4 v_pos;
    glm::vec4 m_color;
    glm::vec4 v_color;
};

class Reconstructor {
    public:
        ~Reconstructor () {
            DestroyMeshBuffers();
            DestroyOptimizerResources();

            for (GLuint slot = 0; slot < 6; ++slot) {
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, slot, 0);
            }
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
            glActiveTexture(GL_TEXTURE0);
        }

        static void GenerateIcosphere (int subdivisions, float radius, std::vector<ObjVertex>& out_positions, std::vector<GLuint>& out_indices) {
            const float t = (1.0f + std::sqrt(5.0f)) / 2.0f;

            std::vector<glm::vec3> pos = {
                {-1,  t,  0}, { 1,  t,  0}, {-1, -t,  0}, { 1, -t,  0},
                { 0, -1,  t}, { 0,  1,  t}, { 0, -1, -t}, { 0,  1, -t},
                { t,  0, -1}, { t,  0,  1}, {-t,  0, -1}, {-t,  0,  1}
            };

            for (glm::vec3& p : pos) {
                p = glm::normalize(p);
            }

            std::vector<glm::uvec3> faces = {
                {0, 11, 5},  {0, 5, 1},   {0, 1, 7},   {0, 7, 10},  {0, 10, 11},
                {1, 5, 9},   {5, 11, 4},  {11, 10, 2}, {10, 7, 6},  {7, 1, 8},
                {3, 9, 4},   {3, 4, 2},   {3, 2, 6},   {3, 6, 8},   {3, 8, 9},
                {4, 9, 5},   {2, 4, 11},  {6, 2, 10},  {8, 6, 7},   {9, 8, 1}
            };

            for (size_t s = 0; s < subdivisions; ++s) {
                std::map<std::pair<GLuint, GLuint>, GLuint> mid_cache;
                std::vector<glm::uvec3> new_faces;
                new_faces.reserve(faces.size() * 4);

                auto get_mid = [&](GLuint idx1, GLuint idx2) -> GLuint {
                    auto key = std::make_pair(std::min(idx1, idx2), std::max(idx1, idx2));
                    auto idxt = mid_cache.find(key);

                    if (idxt != mid_cache.end()) {
                        return idxt -> second;
                    }

                    glm::vec3 mid = glm::normalize((pos[idx1] + pos[idx2]) * 0.5f);
                    uint32_t idx = static_cast<uint32_t>(pos.size());
                    pos.push_back(mid);
                    mid_cache[key] = idx;
                    return idx;
                };

                for (const glm::uvec3& f : faces) {
                    GLuint edge1 = get_mid(f.x, f.y);
                    GLuint edge2 = get_mid(f.y, f.z);
                    GLuint edge3 = get_mid(f.z, f.x);

                    new_faces.push_back({f.x, edge1, edge3});
                    new_faces.push_back({f.y, edge2, edge1});
                    new_faces.push_back({f.z, edge3, edge2});
                    new_faces.push_back({edge1, edge2, edge3});
                }

                faces = std::move(new_faces);
            }

            out_positions.resize(pos.size());
            for (size_t i = 0; i < pos.size(); ++i) {
                out_positions[i].position = pos[i] * radius;
            }

            out_indices.clear();
            out_indices.reserve(faces.size() * 3);
            for (const glm::uvec3& f : faces) {
                out_indices.push_back(f.x);
                out_indices.push_back(f.y);
                out_indices.push_back(f.z);
            }
        }

        static glm::mat4 GenerateViewProj(
            float azimuth_deg,
            float elevation_deg,
            float distance = 2.7f,
            float fov_deg = 60.0f,
            float aspect = 0.75f,
            bool zoom_center_third = true
        ) {
            float azimuth_rad = glm::radians(azimuth_deg);
            float elevation_rad = glm::radians(elevation_deg);

            glm::vec3 eye(
                distance * std::cos(elevation_rad) * std::sin(azimuth_rad),
                distance * std::sin(elevation_rad),
                distance * std::cos(elevation_rad) * std::cos(azimuth_rad)
            );

            glm::vec3 world_up = (std::abs(elevation_deg) > 85.0f)
                ? glm::vec3(0.0f, 0.0f, -1.0f)
                : glm::vec3(0.0f, 1.0f, 0.0f);

            glm::mat4 view = glm::lookAt(eye, glm::vec3(0.0f), world_up);
            glm::mat4 proj = glm::perspective(glm::radians(fov_deg), aspect, 0.1f, 100.0f);

            if (zoom_center_third) {
                proj[0][0] *= 1.5f;
                proj[1][1] *= 1.5f;
            }

            return proj * view;
        }

        static std::vector<glm::vec4> LoadRendererImage (   
            const char* filepath,
            int target_w,
            int target_h,
            bool is_top_view = false,
            float bg_rejection_threshold = 0.03f
        ) {
            int original_w = 0, original_h = 0, channels = 0;
            unsigned char* raw_img = stbi_load(
                filepath,
                &original_w,
                &original_h,
                &channels,
                STBI_rgb_alpha
            );

            if (!raw_img) {
                throw std::runtime_error("Failed to load image: " + std::string(filepath));
            }

            const int work_w = 384;
            const int work_h = std::max(1, (original_h * work_w) / std::max(1, original_w));
            const float inv_255 = 1.0f / 255.0f;

            std::vector<glm::vec4> img(work_w * work_h);
            for (int y = 0; y < work_h; ++y) {
                int src_y = (y * original_h) / work_h;
                for (int x = 0; x < work_w; ++x) {
                    int src_x = (x * original_w) / work_w;
                    size_t src_idx = (src_y * original_w + src_x) * 4;
                    img[y * work_w + x] = glm::vec4(
                        raw_img[src_idx + 0] * inv_255,
                        raw_img[src_idx + 1] * inv_255,
                        raw_img[src_idx + 2] * inv_255,
                        0.0f
                    );
                }
            }
            stbi_image_free(raw_img);

            int x_min = work_w / 6;
            int x_max = work_w * 5 / 6;
            int y_min = work_h / 6;
            int y_max = work_h * 5 / 6;

            int margin_x = std::max(2, (x_max - x_min) / 3);
            int margin_y = std::max(2, (y_max - y_min) / 3);
            const float thresh_sq = bg_rejection_threshold * bg_rejection_threshold;

            if (!is_top_view) {
                int inner_x0 = x_min + margin_x;
                int inner_x1 = x_max - margin_x;

                for (int y = y_min; y <= y_max; ++y) {
                    std::vector<glm::vec3> row_bg;
                    for (int dy = -1; dy <= 1; ++dy) {
                        int sy = std::clamp(y + dy, y_min, y_max);
                        for (int x = x_min; x < inner_x0; x += 2) {
                            row_bg.push_back(glm::vec3(img[sy * work_w + x]));
                        }
                        for (int x = inner_x1 + 1; x <= x_max; x += 2) {
                            row_bg.push_back(glm::vec3(img[sy * work_w + x]));
                        }
                    }

                    for (int x = inner_x0; x <= inner_x1; ++x) {
                        glm::vec3 pix_rgb = glm::vec3(img[y * work_w + x]);
                        float min_dist_sq = 1e9f;
                        for (const glm::vec3& bg : row_bg) {
                            glm::vec3 diff = pix_rgb - bg;
                            float d_sq = glm::dot(diff, diff);
                            if (d_sq < min_dist_sq) {
                                min_dist_sq = d_sq;
                                if (min_dist_sq <= thresh_sq) break;
                            }
                        }
                        if (min_dist_sq > thresh_sq) {
                            img[y * work_w + x].a = 1.0f;
                        }
                    }
                }
            } else {
                std::vector<glm::vec3> top_bg;
                for (int y = y_min; y <= y_max; y += 3) {
                    for (int x = x_min; x < x_min + margin_x; x += 3) top_bg.push_back(glm::vec3(img[y * work_w + x]));
                    for (int x = x_max - margin_x; x <= x_max; x += 3) top_bg.push_back(glm::vec3(img[y * work_w + x]));
                }
                for (int x = x_min; x <= x_max; x += 3) {
                    for (int y = y_min; y < y_min + margin_y; y += 3) top_bg.push_back(glm::vec3(img[y * work_w + x]));
                    for (int y = y_max - margin_y; y <= y_max; y += 3) top_bg.push_back(glm::vec3(img[y * work_w + x]));
                }

                for (int y = y_min + margin_y; y <= y_max - margin_y; ++y) {
                    for (int x = x_min + margin_x; x <= x_max - margin_x; ++x) {
                        glm::vec3 pix_rgb = glm::vec3(img[y * work_w + x]);
                        float min_dist_sq = 1e9f;
                        for (const glm::vec3& bg : top_bg) {
                            glm::vec3 diff = pix_rgb - bg;
                            float d_sq = glm::dot(diff, diff);
                            if (d_sq < min_dist_sq) {
                                min_dist_sq = d_sq;
                                if (min_dist_sq <= thresh_sq) break;
                            }
                        }
                        if (min_dist_sq > thresh_sq) {
                            img[y * work_w + x].a = 1.0f;
                        }
                    }
                }
            }

            auto morphPass = [&](bool dilate, int pix) {
                std::vector<float> next_alpha(work_w * work_h, dilate ? 0.0f : 1.0f);
                for (int y = y_min; y <= y_max; ++y) {
                    for (int x = x_min; x <= x_max; ++x) {
                        float extreme = dilate ? 0.0f : 1.0f;
                        for (int dy = -pix; dy <= pix; ++dy) {
                            for (int dx = -pix; dx <= pix; ++dx) {
                                int ny = std::clamp(y + dy, y_min, y_max);
                                int nx = std::clamp(x + dx, x_min, x_max);
                                float val = img[ny * work_w + nx].a;
                                extreme = dilate ? std::max(extreme, val) : std::min(extreme, val);
                            }
                        }
                        next_alpha[y * work_w + x] = extreme;
                    }
                }
                for (int y = y_min; y <= y_max; ++y) {
                    for (int x = x_min; x <= x_max; ++x) {
                        img[y * work_w + x].a = next_alpha[y * work_w + x];
                    }
                }
            };
            morphPass(true, 6);
            morphPass(false, 3); 

            std::vector<uint8_t> reachable_bg(work_w * work_h, 0);
            std::vector<int> q;
            for (int x = x_min; x <= x_max; ++x) {
                if (img[y_min * work_w + x].a < 0.5f) { reachable_bg[y_min * work_w + x] = 1; q.push_back(y_min * work_w + x); }
                if (img[y_max * work_w + x].a < 0.5f) { reachable_bg[y_max * work_w + x] = 1; q.push_back(y_max * work_w + x); }
            }
            for (int y = y_min; y <= y_max; ++y) {
                if (img[y * work_w + x_min].a < 0.5f) { reachable_bg[y * work_w + x_min] = 1; q.push_back(y * work_w + x_min); }
                if (img[y * work_w + x_max].a < 0.5f) { reachable_bg[y * work_w + x_max] = 1; q.push_back(y * work_w + x_max); }
            }
            size_t head = 0;
            while (head < q.size()) {
                int cur = q[head++];
                int cx = cur % work_w, cy = cur / work_w;
                const int dx4[4] = {1, -1, 0, 0}, dy4[4] = {0, 0, 1, -1};
                for (int d = 0; d < 4; ++d) {
                    int nx = cx + dx4[d], ny = cy + dy4[d];
                    if (nx >= x_min && nx <= x_max && ny >= y_min && ny <= y_max) {
                        int nidx = ny * work_w + nx;
                        if (!reachable_bg[nidx] && img[nidx].a < 0.5f) {
                            reachable_bg[nidx] = 1;
                            q.push_back(nidx);
                        }
                    }
                }
            }
            for (int y = y_min; y <= y_max; ++y) {
                for (int x = x_min; x <= x_max; ++x) {
                    if (!reachable_bg[y * work_w + x]) {
                        img[y * work_w + x].a = 1.0f;
                    }
                }
            }

            std::vector<float> smooth_alpha(work_w * work_h, 0.0f);
            for (int y = std::max(1, y_min - 1); y <= std::min(work_h - 2, y_max + 1); ++y) {
                for (int x = std::max(1, x_min - 1); x <= std::min(work_w - 2, x_max + 1); ++x) {
                    float sum = 0.0f;
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            sum += img[(y + dy) * work_w + (x + dx)].a;
                        }
                    }
                    smooth_alpha[y * work_w + x] = sum / 9.0f;
                }
            }
            for (int i = 0; i < work_w * work_h; ++i) {
                img[i].a = smooth_alpha[i];
            }

            int src_x0 = x_min;
            int src_y0 = y_min;
            int src_w = std::max(1, x_max - x_min);
            int src_h = std::max(1, y_max - y_min);

            float sum_x = 0.0f, sum_y = 0.0f, sum_w = 0.0f;
            for (int y = y_min; y <= y_max; ++y) {
                for (int x = x_min; x <= x_max; ++x) {
                    float a = img[y * work_w + x].a;
                    if (a > 0.5f) {
                        sum_x += x * a;
                        sum_y += y * a;
                        sum_w += a;
                    }
                }
            }
            if (sum_w > 10.0f) {
                float center_x = sum_x / sum_w;
                float center_y = sum_y / sum_w;
                float box_center_x = 0.5f * (x_min + x_max);
                float box_center_y = 0.5f * (y_min + y_max);
                src_x0 += static_cast<int>(std::round(center_x - box_center_x));
                src_y0 += static_cast<int>(std::round(center_y - box_center_y));
            }

            std::vector<glm::vec4> out_rgba(target_w * target_h);
            for (int y = 0; y < target_h; ++y) {
                float v = src_y0 + ((static_cast<float>(target_h - 1 - y) + 0.5f) / target_h) * src_h - 0.5f;
                int y0 = std::clamp(static_cast<int>(std::floor(v)), 0, work_h - 1);
                int y1 = std::min(y0 + 1, work_h - 1);
                float fy = std::clamp(v - y0, 0.0f, 1.0f);

                for (int x = 0; x < target_w; ++x) {
                    float u = src_x0 + ((static_cast<float>(x) + 0.5f) / target_w) * src_w - 0.5f;
                    int x0 = std::clamp(static_cast<int>(std::floor(u)), 0, work_w - 1);
                    int x1 = std::min(x0 + 1, work_w - 1);
                    float fx = std::clamp(u - x0, 0.0f, 1.0f);

                    glm::vec4 c00 = img[y0 * work_w + x0];
                    glm::vec4 c10 = img[y0 * work_w + x1];
                    glm::vec4 c01 = img[y1 * work_w + x0];
                    glm::vec4 c11 = img[y1 * work_w + x1];

                    glm::vec4 c = glm::mix(glm::mix(c00, c10, fx), glm::mix(c01, c11, fx), fy);
                    out_rgba[y * target_w + x] = glm::vec4(c.r * c.a, c.g * c.a, c.b * c.a, c.a);
                }
            }

            int fg_pixels = 0;
            for (glm::vec4 pixel : out_rgba) {
                if (pixel.a > 0.5f) fg_pixels++;
            }

            std::cout << filepath << " foreground coverage: "
                      << (100.0f * fg_pixels / (target_w * target_h)) << "%\n";

            static char count = 'a';

            std::ofstream ppm((std::string("debug_mask") + count++ + std::string(".ppm")), std::ios::binary);
            ppm << "P5\n" << target_w << " " << target_h << "\n255\n";
            for (int y = target_h - 1; y >= 0; --y) { // Flip back right-side-up for viewing
                for (int x = 0; x < target_w; ++x) {
                    unsigned char val = static_cast<unsigned char>(std::clamp(out_rgba[y * target_w + x].a, 0.0f, 1.0f) * 255.0f);
                    ppm.put(val);
                }
            }

            return out_rgba;
        }

       static std::vector<glm::vec4> LoadTransparentPNG(
            const char* filepath,
            int target_w,
            int target_h
        ) {
            int orig_w = 0, orig_h = 0, channels = 0;
            unsigned char* raw = stbi_load(filepath, &orig_w, &orig_h, &channels, STBI_rgb_alpha);
            if (!raw) {
                throw std::runtime_error("Failed to load PNG: " + std::string(filepath));
            }

            const float inv_255 = 1.0f / 255.0f;
            std::vector<glm::vec4> out_rgba(target_w * target_h);

            for (int y = 0; y < target_h; ++y) {
                // Flip Y so OpenGL bottom-left (0,0) matches image top-left
                int src_y = ((target_h - 1 - y) * orig_h) / target_h;
                for (int x = 0; x < target_w; ++x) {
                    int src_x = (x * orig_w) / target_w;
                    size_t idx = (src_y * orig_w + src_x) * 4;

                    float r = raw[idx + 0] * inv_255;
                    float g = raw[idx + 1] * inv_255;
                    float b = raw[idx + 2] * inv_255;
                    float a = raw[idx + 3] * inv_255; // Exact alpha channel from PNG

                    out_rgba[y * target_w + x] = glm::vec4(r * a, g * a, b * a, a);
                }
            }

            stbi_image_free(raw);
            return out_rgba;
        }
       
        void Optimize (
            std::vector<ObjVertex>& vertices,
            const std::vector<GLuint>& indices,
            const std::vector<CameraView>& views,
            int image_width,
            int image_height,
            int iterations = 1500,
            float lr_position = 0.003f,
            float lr_color = 0.015f,
            float smooth_strength = 0.10f
        ) {
            if (vertices.empty() || indices.empty() || views.empty()) {
                throw std::invalid_argument("Reconstructor::Optimize received empty buffers or views.");
            }
            if (views.size() > 16) {
                throw std::invalid_argument("Reconstructor::Optimize can only handle 16 views or less per batch");
            }

            DestroyMeshBuffers();
            DestroyOptimizerResources();

            const int vertex_count = static_cast<int>(vertices.size());
            const int face_count = static_cast<int>(indices.size() / 3);
            const int view_count = static_cast<int>(views.size());
            const int index_count = static_cast<int>(indices.size());

            sort_size = 1;
            while (sort_size < static_cast<uint32_t>(face_count)) sort_size <<= 1;

            std::vector<GPUVertex> gpu_vertices(vertex_count);
            for (size_t i = 0; i < vertex_count; ++i) {
                gpu_vertices[i].position = glm::vec4(vertices[i].position, 1.0f);
                gpu_vertices[i].normal = glm::vec4(vertices[i].normal, 0.0f);
                gpu_vertices[i].color = glm::vec4(0.5f, 0.5f, 0.5f, 1.0f);
            }

            sort_init_program_ = Shader::CreateComputeShaderProgram("sort_init.comp", sortInitComp);
            sort_step_program_ = Shader::CreateComputeShaderProgram("sort_step.comp", sortStepComp);
            raster_program_ = Shader::CreateComputeShaderProgram("raster_grad.comp", rasterGradComp);
            smoothing_program_ = Shader::CreateComputeShaderProgram("smoothing.comp", smoothingComp);
            adam_step_program_ = Shader::CreateComputeShaderProgram("adam_step.comp", adamStepComp);
            normals_program_ = Shader::CreateComputeShaderProgram("normals.comp", normalsComp);

            if (!glIsProgram(sort_init_program_) || !glIsProgram(sort_step_program_) || !glIsProgram(raster_program_) || !glIsProgram(smoothing_program_) || !glIsProgram(adam_step_program_) || !glIsProgram(normals_program_)) {
                throw std::runtime_error("One or more compute shader programs failed to compile/link!");
            }

            glGenTextures(1, &target_tex_array_);
            glBindTexture(GL_TEXTURE_2D_ARRAY, target_tex_array_);
            glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA32F, image_width, image_height, view_count);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

            for (size_t view = 0; view < view_count; ++view) {
                if (views[view].target_rgba.size() != static_cast<size_t>(image_width * image_height)) {
                    throw std::runtime_error("CameraView target_rgba does not equal image_width * image_height");
                }

                glTexSubImage3D(
                    GL_TEXTURE_2D_ARRAY, 0, 0, 0, view,
                    image_width, image_height, 1,
                    GL_RGBA, GL_FLOAT, views[view].target_rgba.data()
                );
            }

            glGenBuffers(1, &vertex_buffer_id_);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, vertex_buffer_id_);
            glBufferData(GL_SHADER_STORAGE_BUFFER, gpu_vertices.size() * sizeof(GPUVertex), gpu_vertices.data(), GL_DYNAMIC_DRAW);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, vertex_buffer_id_);

            glGenBuffers(1, &index_buffer_id_);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, index_buffer_id_);
            glBufferData(GL_SHADER_STORAGE_BUFFER, indices.size() * sizeof(GLuint), indices.data(), GL_DYNAMIC_DRAW);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, index_buffer_id_);

            std::vector<GPUGradient> zeroGrads(vertex_count);
            glGenBuffers(1, &grad_buffer_id_);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, grad_buffer_id_);
            glBufferData(GL_SHADER_STORAGE_BUFFER, zeroGrads.size() * sizeof(GPUGradient), zeroGrads.data(), GL_DYNAMIC_DRAW);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, grad_buffer_id_);

            std::vector<AdamMoments> zeroMoments(vertex_count);
            glGenBuffers(1, &adam_buffer_id_);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, adam_buffer_id_);
            glBufferData(GL_SHADER_STORAGE_BUFFER, zeroMoments.size() * sizeof(AdamMoments), zeroMoments.data(), GL_DYNAMIC_DRAW);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, adam_buffer_id_);

            glGenBuffers(1, &sorted_faces_buffer_id_);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, sorted_faces_buffer_id_);
            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<size_t>(view_count) * sort_size * sizeof(GLuint), nullptr, GL_DYNAMIC_COPY);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, sorted_faces_buffer_id_);

            glGenBuffers(1, &sorted_depths_buffer_id_);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, sorted_depths_buffer_id_);
            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<size_t>(view_count) * sort_size * sizeof(float), nullptr, GL_DYNAMIC_COPY);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, sorted_depths_buffer_id_);

            glGenBuffers(1, &smoothing_temp_buffer_id_);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, smoothing_temp_buffer_id_);
            glBufferData(GL_SHADER_STORAGE_BUFFER, gpu_vertices.size() * sizeof(GPUVertex), gpu_vertices.data(), GL_DYNAMIC_COPY);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, smoothing_temp_buffer_id_);

            std::vector<glm::mat4> view_proj_array(view_count);
            for (size_t view = 0; view < view_count; ++view) {
                view_proj_array[view] = views[view].view_proj;
            }

            glUseProgram(sort_init_program_);
            glUniformMatrix4fv(glGetUniformLocation(sort_init_program_, "uViewProj"), view_count, GL_FALSE, glm::value_ptr(view_proj_array[0]));
            glUniform1i(glGetUniformLocation(sort_init_program_, "uNumFaces"), face_count);
            glUniform1i(glGetUniformLocation(sort_init_program_, "uSortSize"), sort_size);

            glUseProgram(sort_step_program_);
            glUniform1ui(glGetUniformLocation(sort_step_program_, "uSortSize"), static_cast<GLuint>(sort_size));
            GLint stage_k_loc = glGetUniformLocation(sort_step_program_, "uStageK");
            GLint step_j_loc = glGetUniformLocation(sort_step_program_, "uStepJ");

            glUseProgram(raster_program_);
            glUniform1i(glGetUniformLocation(raster_program_, "uTargetViews"), 0);
            glUniformMatrix4fv(glGetUniformLocation(raster_program_, "uViewProj"), view_count, GL_FALSE, glm::value_ptr(view_proj_array[0]));
            glUniform1i(glGetUniformLocation(raster_program_, "uNumFaces"), face_count);
            glUniform1i(glGetUniformLocation(raster_program_, "uWidth"), image_width);
            glUniform1i(glGetUniformLocation(raster_program_, "uHeight"), image_height);
            GLint sigma_loc = glGetUniformLocation(raster_program_, "uSigma");
            glUniform1i(glGetUniformLocation(raster_program_, "uSortSize"), sort_size);

            glUseProgram(smoothing_program_);
            glUniform1i(glGetUniformLocation(smoothing_program_, "uNumVerts"), vertex_count);
            glUniform1i(glGetUniformLocation(smoothing_program_, "uNumFaces"), face_count);
            GLint weight_loc = glGetUniformLocation(smoothing_program_, "uStrength");

            glUseProgram(adam_step_program_);
            glUniform1i(glGetUniformLocation(adam_step_program_, "uNumVerts"), vertex_count);
            glUniform1f(glGetUniformLocation(adam_step_program_, "uInvViews"), 1.0f / static_cast<float>(view_count));
            GLint lr_pos_loc = glGetUniformLocation(adam_step_program_, "uLrPos");
            GLint lr_color_loc = glGetUniformLocation(adam_step_program_, "uLrColor");
            GLint bc1_loc = glGetUniformLocation(adam_step_program_, "uBc1");
            GLint bc2_loc = glGetUniformLocation(adam_step_program_, "uBc2");

            glUseProgram(normals_program_);
            glUniform1i(glGetUniformLocation(normals_program_, "uNumVerts"), vertex_count);
            glUniform1i(glGetUniformLocation(normals_program_, "uNumFaces"), face_count);

            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D_ARRAY, target_tex_array_);

            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, vertex_buffer_id_);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, index_buffer_id_);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, grad_buffer_id_);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, adam_buffer_id_);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, sorted_faces_buffer_id_);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, sorted_depths_buffer_id_);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, smoothing_temp_buffer_id_);

            const GLuint groups_x = static_cast<GLuint>((image_width + 15) / 16);
            const GLuint groups_y = static_cast<GLuint>((image_height + 15) / 16);
            const GLuint vertex_groups = static_cast<GLuint>((vertex_count + 63) / 64);
            const GLuint init_groups = (sort_size + 255u) / 256u;
            const GLuint step_groups = ((sort_size >> 1u) + 255u) / 256u;

            float sigma_start = 0.065f;
            float sigma_end = 0.004f;

            for (int iter = 0; iter < iterations; ++iter) {
                float sigma;
                float progress = static_cast<float>(iter) / static_cast<float>(std::max(1, iterations - 1));
                float lr_scale = std::max(0.1f, 0.5f * (1.0f + std::cos(3.14159265f * progress)));

                if (progress < 0.3f) {
                    sigma = sigma_start;
                } else {
                    float t = (progress - 0.3f) / 0.7f;
                    float cosine_t = 0.5f * (1.0f - std::cos(3.14159265 * t));
                    sigma = glm::mix(sigma_start, sigma_end, cosine_t);
                }

                glUseProgram(sort_init_program_);
                glDispatchCompute(init_groups, 1, static_cast<GLuint>(view_count));
                glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

                glUseProgram(sort_step_program_);
                for (uint32_t k = 2; k <= sort_size; k <<= 1) {
                    glUniform1ui(stage_k_loc, k);
                    for (uint32_t j = k >> 1; j > 0; j >>= 1) {
                        glUniform1ui(step_j_loc, j);
                        glDispatchCompute(step_groups, 1, static_cast<GLuint>(view_count));
                        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
                    }
                }

                glUseProgram(raster_program_);
                glUniform1f(sigma_loc, sigma);
                glDispatchCompute(groups_x, groups_y, static_cast<GLuint>(view_count));
                glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

                if (iter == 0) {
                    glFinish();
                    std::vector<GPUGradient> debug_grads(vertex_count);
                    glBindBuffer(GL_SHADER_STORAGE_BUFFER, grad_buffer_id_);
                    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, debug_grads.size() * sizeof(GPUGradient), debug_grads.data());
                    
                    int non_zero = 0;
                    glm::ivec3 max_g(0);
                    for (const auto& g : debug_grads) {
                        if (g.d_pos.x != 0 || g.d_pos.y != 0 || g.d_pos.z != 0) non_zero++;
                        max_g = glm::max(max_g, glm::abs(glm::ivec3(g.d_pos)));
                    }
                    std::cout << "\n[DEBUG iter 0] non_zero_grads: " << non_zero << "/" << vertex_count
                            << " | max_abs_grad: (" << max_g.x << ", " << max_g.y << ", " << max_g.z << ")\n";
                }

                glUseProgram(adam_step_program_);
                glUniform1f(lr_pos_loc, lr_position * lr_scale);
                glUniform1f(lr_color_loc, lr_color * lr_scale);
                glUniform1f(bc1_loc, 1.0f - std::pow(0.9f, iter + 1));
                glUniform1f(bc2_loc, 1.0f - std::pow(0.999f, iter+1));
                glDispatchCompute(vertex_groups, 1, 1);
                glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

                glUseProgram(normals_program_);
                glDispatchCompute(vertex_groups, 1, 1);
                glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
                
                glUseProgram(smoothing_program_);    
                glUniform1f(weight_loc, smooth_strength * lr_scale);

                for (size_t i = 0; i < 1; ++i) {
                    glBindBuffer(GL_COPY_READ_BUFFER, vertex_buffer_id_);
                    glBindBuffer(GL_COPY_WRITE_BUFFER, smoothing_temp_buffer_id_);
                    glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, vertex_count * sizeof(GPUVertex));
                    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

                    glDispatchCompute(vertex_groups, 1, 1);
                    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
                }
                if (iter % 75 == 0) {
                    glfwPollEvents();
                    std::cout << "\r\033" << "Progress: " << progress * 100 << "%" << std::flush;
                    
                    glFinish();
                }
            }

            glUseProgram(normals_program_);
            glDispatchCompute(vertex_groups, 1, 1);
            glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);

            glFinish();

            std::cout << "\r\033" << "Progress: 100%" << "\n";

            std::vector<GPUVertex> out_vertices(vertex_count);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, vertex_buffer_id_);
            glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, out_vertices.size() * sizeof(GPUVertex), out_vertices.data());
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

            std::vector<GLuint> out_indices(index_count);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, index_buffer_id_);
            glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, out_indices.size() * sizeof(GLuint), out_indices.data());
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

            for (size_t i = 0; i < out_vertices.size(); ++i) {
                vertices[i].position = glm::vec3(out_vertices[i].position);
                vertices[i].normal = glm::vec3(out_vertices[i].normal);
            }

            DestroyOptimizerResources();
            DestroyMeshBuffers();

            std::cout << "Finished Generating" << std::endl;
        }

    private: 

        GLuint raster_program_ = 0;
        GLuint smoothing_program_ = 0;
        GLuint adam_step_program_ = 0;
        GLuint normals_program_ = 0;
        GLuint sort_init_program_ = 0;
        GLuint sort_step_program_ = 0;

        GLuint target_tex_array_ = 0;
        GLuint vertex_buffer_id_ = 0;
        GLuint smoothing_temp_buffer_id_ = 0;
        GLuint index_buffer_id_ = 0;
        GLuint grad_buffer_id_ = 0;
        GLuint adam_buffer_id_ = 0;
        GLuint sorted_faces_buffer_id_ = 0;
        GLuint sorted_depths_buffer_id_ = 0;

        uint32_t sort_size = 1;

        void DestroyMeshBuffers() {
            if (vertex_buffer_id_) glDeleteBuffers(1, &vertex_buffer_id_);
            if (index_buffer_id_) glDeleteBuffers(1, &index_buffer_id_);
            if (smoothing_temp_buffer_id_) glDeleteBuffers(1, &smoothing_temp_buffer_id_);
        }

        void DestroyOptimizerResources() {
            glUseProgram(0);

            auto safeDeleteProgram = [](GLuint& programID) {
                if (programID != 0) {
                    if (glIsProgram(programID)) {
                        glDeleteProgram(programID);
                    }
                    programID = 0;
                }
            };

            safeDeleteProgram(sort_init_program_);
            safeDeleteProgram(sort_step_program_);
            safeDeleteProgram(raster_program_);
            safeDeleteProgram(smoothing_program_);
            safeDeleteProgram(adam_step_program_);
            safeDeleteProgram(normals_program_);

            if (target_tex_array_ != 0) {
                if (glIsTexture(target_tex_array_)) {
                    glDeleteTextures(1, &target_tex_array_);
                }
                target_tex_array_ = 0;
            }

            auto safeDeleteBuffer = [](GLuint& bufferID) {
                if (bufferID != 0) {
                    if (glIsBuffer(bufferID)) {
                        glDeleteBuffers(1, &bufferID);
                    }
                    bufferID = 0;
                }
            };

            safeDeleteBuffer(grad_buffer_id_);
            safeDeleteBuffer(adam_buffer_id_);
            safeDeleteBuffer(sorted_faces_buffer_id_);
            safeDeleteBuffer(sorted_depths_buffer_id_);

            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        }

        static inline float ShadowInvariantDistance (const glm::vec3& rgb, const glm::vec3& bg_rgb, float brightness_weight) {
            float sum_pix = rgb.r + rgb.g + rgb.b + 1e-4f;
            float sum_bg = bg_rgb.r + bg_rgb.g + bg_rgb.b + 1e-4f;

            glm::vec2 chroma_pix(rgb.r / sum_pix, rgb.g / sum_pix);
            glm::vec2 chroma_bg(bg_rgb.r / sum_bg, bg_rgb.g / sum_bg);
            float chroma_diff = glm::distance(chroma_pix, chroma_bg);

            float lum_pix = glm::dot(rgb, glm::vec3(0.299f, 0.587f, 0.114f));
            float lum_bg = glm::dot(bg_rgb, glm::vec3(0.299f, 0.587f, 0.114f));
            float lum_diff = std::abs(lum_pix - lum_bg);

            return chroma_diff + brightness_weight + lum_diff;
        }
};