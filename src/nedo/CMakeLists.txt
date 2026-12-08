lila_module(lila_nedo Scene
    Network.cpp
    Network.h)
target_link_libraries(lila_nedo PUBLIC lila_ops TBB::tbb)
