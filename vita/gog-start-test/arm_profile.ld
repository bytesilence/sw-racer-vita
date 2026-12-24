SECTIONS
{
    .gcov_info : ALIGN(4)
    {
        PROVIDE(__gcov_info_start = .);
        KEEP(*(.gcov_info))
        PROVIDE(__gcov_info_end = .);
    }
}
INSERT AFTER .data;
