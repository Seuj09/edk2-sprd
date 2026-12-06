DefinitionBlock("DSDT.aml", "DSDT", 0x02, "SPRDD ", "UMS9230 ", 1)
{
    Scope (\_SB)
    {
        Include ("addSub.asl")
        Include ("dsdt_common.asl")
    }
}
