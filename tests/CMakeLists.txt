# tests 自管理——由根 CMakeLists.txt 的 U1C_BUILD_TESTS 开关挂载（开关默认值
# 随功能的推导在根上）。四个无框架 assert 式 exe 各随其功能，功能关即不建：
#   u1c_tests      —— migrate/geometry 层对照 dump（依赖 CONVERT；golden 回放
#                     由消费方仓库驱动——snapmaker-3mf-agent 的 tests/replay.py）
#   u1c_mesh_tests —— mesh_to_3mf_buffer 内存输出版对照（依赖 MESH；pack ≡ save
#                     条目一致 / 报告对齐 / 档案可开 / 确定性 / 出口互斥）
#   u1c_glb_tests  —— glb_to_3mf_buffer 对照 + 变换/几何/材质正确性（依赖 GLB；
#                     内置 GLB 字节构造器现场合成用例）
#   u1c_stl_tests  —— stl_to_3mf_buffer 对照（依赖 STL；binary/ASCII 字节构造
#                     器现场合成，报告形态/确定性/多盘/负例）
# Python 侧端到端（e2e/golden 回放）在消费方仓库，不经本 CMake。
if(U1C_FEATURE_CONVERT)
  add_executable(u1c_tests m2_dump.cpp)
  if(MSVC)
    target_compile_options(u1c_tests PRIVATE /utf-8 /W4 /permissive-)
  endif()
  target_include_directories(u1c_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
  target_link_libraries(u1c_tests PRIVATE u1c_conv_threemf)  # migrate 层 + geometry 对照 dump
endif()

if(U1C_FEATURE_MESH)
  add_executable(u1c_mesh_tests mesh_buffer_test.cpp)
  if(MSVC)
    target_compile_options(u1c_mesh_tests PRIVATE /utf-8 /W4 /permissive-)
  endif()
  target_include_directories(u1c_mesh_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
  target_link_libraries(u1c_mesh_tests PRIVATE u1c_conv_mesh)  # mesh_to_3mf(_buffer) + ThreemfDoc::load
endif()

if(U1C_FEATURE_GLB)
  add_executable(u1c_glb_tests glb_buffer_test.cpp)
  if(MSVC)
    target_compile_options(u1c_glb_tests PRIVATE /utf-8 /W4 /permissive-)
  endif()
  target_include_directories(u1c_glb_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
  # glb_to_3mf(_buffer) + ThreemfDoc::load + pugixml（经 u1c_base PUBLIC 传递）
  target_link_libraries(u1c_glb_tests PRIVATE u1c_conv_glb)
endif()

if(U1C_FEATURE_STL)
  add_executable(u1c_stl_tests stl_buffer_test.cpp)
  if(MSVC)
    target_compile_options(u1c_stl_tests PRIVATE /utf-8 /W4 /permissive-)
  endif()
  target_include_directories(u1c_stl_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
  # stl_to_3mf_buffer + ThreemfDoc::load（经 u1c_conv_mesh→u1c_base PUBLIC 传递）
  target_link_libraries(u1c_stl_tests PRIVATE u1c_conv_stl)
endif()
