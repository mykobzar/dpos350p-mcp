set_device -device_version C GW1N-LV9EQ176C6/I5
add_file mcb_base.v
add_file mcb_bus.v
add_file mcb_osc.v
add_file mcb_svc.v
add_file mcb_rx.v
add_file mcb_word.v
add_file mcb_out.v
add_file mcb_gen.v
add_file s9_ana.v
add_file trig_cmpp.v
add_file fst_trig.v
add_file fst_ring.v
add_file fst_frm.v
add_file frm_pclk.v
add_file fst_part.v
add_file fast.v
add_file pins_loc.cst
add_file t.sdc
set_option -top_module scope_top
set_option -output_base_name s
set_option -use_sspi_as_gpio 1
set_option -use_mspi_as_gpio 1
set_option -use_ready_as_gpio 1
set_option -use_done_as_gpio 1
set_option -bit_security 0
set_option -oreg_in_iob 1
set_option -ioreg_in_iob 1
set_option -user_code 0x0000F2FA
set_option -place_option 4
set_option -route_option 1
set_option -opt_goal timing
set_option -map_option 2
run all
