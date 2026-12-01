@echo off
rem Renders preset snapshots into tests\out (Fixed BPM mode, no audio needed).
cd /d "%~dp0.."
if not exist tests\out mkdir tests\out
if not exist tests\scene.png build\make-scene.exe tests\scene.png
set S=tests\scene.png
call tests\run.cmd %S% tests\out\a_static "{\"audio_mode\":2,\"l0_react\":0,\"l0_rest\":100,\"max_coc\":30}" 1 1 >nul
call tests\run.cmd %S% tests\out\b_pulse "{\"audio_mode\":2,\"fixed_bpm\":60,\"max_coc\":30,\"l0_release\":600}" 2 8 >nul
call tests\run.cmd %S% tests\out\c_four "{\"audio_mode\":2,\"show_overlay\":true,\"l1_on\":true,\"l1_react\":0,\"l1_rest\":100,\"l2_on\":true,\"l2_react\":0,\"l2_rest\":100,\"l3_on\":true,\"l3_react\":0,\"l3_rest\":100,\"l0_react\":0,\"l0_rest\":100,\"l0_radius\":12,\"l0_cy\":75}" 1 1 >nul
call tests\run.cmd %S% tests\out\d_swirl "{\"audio_mode\":2,\"bokeh_shape\":3,\"shape_amt\":90,\"highlight\":100,\"highlight_thr\":40,\"l0_react\":0,\"l0_rest\":100,\"l0_radius\":20,\"max_coc\":40}" 1 1 >nul
call tests\run.cmd %S% tests\out\e_blades "{\"audio_mode\":2,\"bokeh_shape\":1,\"blades\":6,\"highlight\":80,\"l0_react\":0,\"l0_rest\":100,\"l0_shape\":2,\"l0_radius\":12,\"l0_angle\":-8,\"max_coc\":36}" 1 1 >nul
echo batch done
