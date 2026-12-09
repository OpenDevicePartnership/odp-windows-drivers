// Example device declaration for ACPI-HID proxy device
// Hardware IDs and DSM methods are provisional - we need to actually standardize these before using them in a product.

DefinitionBlock ("ACPITABL.DAT", "SSDT", 0x02, "ODP", "HIDTHERM", 0x1)
{
    // Existing physical HID transport device, not a sensor collection.
    // The path can equally identify HID over I3C or eSPI; no bus address is used.
    External (\_SB.OHI2, DeviceObj)

    Scope (\_SB)
    {
        Device (HTS0)
        {
            Name (_HID, "ODPH0001") // TODO - need to get an actual hardware ID assigned
            Name (_UID, 0)

            Name (_DEP, Package () { \_SB.OHI2 })

            Method (_DSM, 4, NotSerialized)
            {
                If (LEqual (Arg0, ToUUID ("519e44ba-6191-4f03-815e-3d4434bb0f8a")))
                {
                    If (LEqual (Arg1, One))
                    {
                        If (LEqual (Arg2, Zero))
                        {
                            // Supported function bits: 0 and 10 (not function 1).
                            Return (Buffer (2) { 0x01, 0x04 })
                        }
                        If (LEqual (Arg2, 10)) // TODO - this functionality is not yet standardized and this DSM operation ID will probably need to change as part of standardization
                        {
                            // Absolute namespace path and exact, trimmed published
                            // DEVPKEY_HidThermal_DeviceId (ASCII, case-sensitive).
                            Return (Package (2) { "\\_SB.OHI2", "SENSOR0" })
                        }
                    }
                }
                Return (Buffer (1) { 0x00 })
            }
        }

        // Example thermal zone that references the sensor
        // ThermalZone (HTZ0)
        // {
        //     Name (_DEP, Package () { \_SB.HTS0 })
        //     Method (_DSM, 4, NotSerialized)
        //     {
        //         // EXISTING Microsoft thermal extensions contract, revision 0.
        //         // Function 2 returns a device reference, NOT the HID binding.
        //         If (LEqual (Arg0, ToUUID ("14d399cd-7a27-4b18-8fb4-7cb7b9f4e500")))
        //         {
        //             If (LEqual (Arg1, Zero))
        //             {
        //                 If (LEqual (Arg2, Zero))
        //                 {
        //                     Return (Buffer (1) { 0x05 })
        //                 }
        //                 If (LEqual (Arg2, 2))
        //                 {
        //                     Return (\_SB.HTS0)
        //                 }
        //             }
        //         }
        //         Return (Buffer (1) { 0x00 })
        //     }
        // }
    }
}
