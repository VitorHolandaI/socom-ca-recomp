#include "MiniTest.h"
#include <cstdlib>
#include <iostream>
#include <string>

void register_code_generator_tests();
void register_ps2_memory_tests();
void register_ps2_vu1_tests();
void register_ps2_vu1_fmac_lanes_tests();
void register_ps2_vu1_clip_pass_tests();
void register_ps2_vu1_command_trace_tests();
void register_ps2_vu1_native_transform_tests();
void register_ps2_vu1_native_emit_tests();
void register_ps2_vu1_native_shade_tests();
void register_ps2_vu1_native_pass_tests();
void register_ps2_pmfhl_tests();
void register_ps2_gs_unclipped_tests();
void register_ps2_gpu_vertex_batch_tests();
void register_ps2_vif1_stall_tests();
void register_ps2_vu_tests();
void register_ps2_vif1_async_tests();
void register_ps2_gif_arbiter_tests();
void register_ps2_cpu_affinity_tests();
void register_ps2_display_flips_tests();
void register_ps2_guest_frame_meter_tests();
void register_ps2_vu1_interpreted_trace_tests();
void register_ps2_vu0_caller_trace_tests();
void register_iop_printf_format_tests();
void register_ps2_spu2_tests();
void register_ps2_spu2_output_tests();
void register_ps2_pad_autocross_tests();
void register_ps2_pad_script_tests();
void register_ps2_pc_controls_tests();
void register_ps2_mic_tests();
void register_pad_input_tests();
void register_ps2_mouse_aim_tests();
void register_ps2_widescreen_tests();
void register_ps2_vblank_pacing_tests();
void register_ps2_gamepad_mappings_tests();
void register_ps2_evdev_input_tests();
void register_ps2_gs_texture_source_tests();
void reset_ps2_test_function_table();

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        std::cerr << "uso: suites_tests <suite>\n";
        return 2;
    }
    const std::string suite = argv[1];
    MiniTest::BeforeEach(reset_ps2_test_function_table);
    if (suite == "code_generator") register_code_generator_tests();
    else if (suite == "ps2_memory") register_ps2_memory_tests();
    else if (suite == "ps2_vu1") register_ps2_vu1_tests();
    else if (suite == "vu1_fmac_lanes") register_ps2_vu1_fmac_lanes_tests();
    else if (suite == "vu1_clip_pass") register_ps2_vu1_clip_pass_tests();
    else if (suite == "vu1_command_trace") register_ps2_vu1_command_trace_tests();
    else if (suite == "vu1_native_transform") register_ps2_vu1_native_transform_tests();
    else if (suite == "vu1_native_emit") register_ps2_vu1_native_emit_tests();
    else if (suite == "vu1_native_shade") register_ps2_vu1_native_shade_tests();
    else if (suite == "vu1_native_pass") register_ps2_vu1_native_pass_tests();
    else if (suite == "pmfhl") register_ps2_pmfhl_tests();
    else if (suite == "gs_unclipped") register_ps2_gs_unclipped_tests();
    else if (suite == "gpu_vertex_batch") register_ps2_gpu_vertex_batch_tests();
    else if (suite == "ps2_vif1") register_ps2_vif1_stall_tests();
    else if (suite == "ps2_vu") register_ps2_vu_tests();
    else if (suite == "vif1_async") register_ps2_vif1_async_tests();
    else if (suite == "gif_arbiter") register_ps2_gif_arbiter_tests();
    else if (suite == "cpu_affinity") register_ps2_cpu_affinity_tests();
    else if (suite == "display_flips") register_ps2_display_flips_tests();
    else if (suite == "guest_frame_meter") register_ps2_guest_frame_meter_tests();
    else if (suite == "vu1_interpreted_trace") register_ps2_vu1_interpreted_trace_tests();
    else if (suite == "vu0_caller_trace") register_ps2_vu0_caller_trace_tests();
    else if (suite == "iop_printf_format") register_iop_printf_format_tests();
    else if (suite == "ps2_spu2") register_ps2_spu2_tests();
    else if (suite == "ps2_spu2_output") register_ps2_spu2_output_tests();
    else if (suite == "ps2_pad_autocross") register_ps2_pad_autocross_tests();
    else if (suite == "ps2_pad_script") register_ps2_pad_script_tests();
    else if (suite == "ps2_pc_controls") register_ps2_pc_controls_tests();
    else if (suite == "ps2_mic") register_ps2_mic_tests();
    else if (suite == "pad_input") register_pad_input_tests();
    else if (suite == "ps2_mouse_aim") register_ps2_mouse_aim_tests();
    else if (suite == "ps2_widescreen") register_ps2_widescreen_tests();
    else if (suite == "ps2_vblank_pacing") register_ps2_vblank_pacing_tests();
    else if (suite == "ps2_gamepad_mappings") register_ps2_gamepad_mappings_tests();
    else if (suite == "ps2_evdev_input") register_ps2_evdev_input_tests();
    else if (suite == "gs_texture_source") register_ps2_gs_texture_source_tests();
    else { std::cerr << "suite desconhecida: " << suite << "\n"; return 2; }
    const int result = MiniTest::Run();
    std::cout.flush();
    std::_Exit(result);
}
