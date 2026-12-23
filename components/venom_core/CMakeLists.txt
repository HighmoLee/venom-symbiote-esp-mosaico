idf_component_register(SRCS "SkeletonSystem.cpp" "MetaballSystem.cpp" "PhysiologySystem.cpp"
        "RelationshipSystem.cpp" "FluidSymbolSystem.cpp" "NeuralDrive.cpp"
        "CreatureAI.cpp" "ExpressionLayer.cpp" "RhythmDetector.cpp"
        "TentacleRenderer.cpp" "PreyBugSystem.cpp" "PredatorSystem.cpp"
        "EyeSystem.cpp" "VoronoiSurface.cpp" "Renderer.cpp" "LLMClient.cpp" "venom_bridge.cpp"
        "ImpactPhysics.cpp" "CrackSystem.cpp" "DisplayGlitch.cpp" "GlassBreach.cpp" "BreachBehavior.cpp"
        "TendrilBreakthrough.cpp" "VenomStudentNet.cpp"
    INCLUDE_DIRS "include"
    REQUIRES freertos esp_timer log mbedtls nvs_flash)

# The upstream code is Arduino-era C++ that was never written for -Werror.
# Downgrade diagnostics that flag style or HUD text truncation rather than
# real faults, and leave genuine errors fatal.
target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wno-error=maybe-uninitialized
    -Wno-error=unused-but-set-variable
    -Wno-error=stringop-truncation
    -Wno-error=format-truncation)

# Size optimisation is fine for the rest of the firmware, but this component is
# the render pipeline: its per-pixel loops lose ~30% of the CRAWL frame rate at
# -Os (measured 19 -> 12..16 fps). Compile it for speed and keep -Os elsewhere.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
