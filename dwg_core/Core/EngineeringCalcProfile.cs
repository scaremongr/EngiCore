using System;

namespace AiDwgCore.Core
{
    public sealed class EngineeringCalcProfile
    {
        public string Id { get; }
        public string StandardRef { get; }
        public double ThreePhaseVoltageV { get; }
        public double SinglePhaseVoltageV { get; }
        public double RhoCuOhmMm2PerM { get; }
        public double RhoAlOhmMm2PerM { get; }
        public double DefaultCosPhi { get; }
        public double DefaultMaxDropPct { get; }

        private EngineeringCalcProfile(
            string id,
            string standardRef,
            double threePhaseVoltageV,
            double singlePhaseVoltageV,
            double rhoCuOhmMm2PerM,
            double rhoAlOhmMm2PerM,
            double defaultCosPhi,
            double defaultMaxDropPct)
        {
            Id = id;
            StandardRef = standardRef;
            ThreePhaseVoltageV = threePhaseVoltageV;
            SinglePhaseVoltageV = singlePhaseVoltageV;
            RhoCuOhmMm2PerM = rhoCuOhmMm2PerM;
            RhoAlOhmMm2PerM = rhoAlOhmMm2PerM;
            DefaultCosPhi = defaultCosPhi;
            DefaultMaxDropPct = defaultMaxDropPct;
        }

        public static EngineeringCalcProfile Resolve(string profileId)
        {
            string norm = string.IsNullOrWhiteSpace(profileId)
                ? "gost_29322_2014"
                : profileId.Trim().ToLowerInvariant();

            switch (norm)
            {
                case "gost_29322_2014":
                case "gost_29322":
                case "iec_60038":
                    return new EngineeringCalcProfile(
                        "gost_29322_2014",
                        "ГОСТ 29322-2014 (IEC 60038) / ПУЭ-7",
                        400.0,
                        230.0,
                        0.0175,
                        0.0282,
                        0.85,
                        5.0);

                case "gost_32144_2013":
                case "gost":
                case "ru_gost":
                    return new EngineeringCalcProfile(
                        "gost_32144_2013",
                        "ГОСТ 32144-2013 п. 4.2.2 / ПУЭ-7",
                        380.0,
                        220.0,
                        0.0175,
                        0.0282,
                        0.85,
                        5.0);

                case "pue_legacy_380":
                case "pue_380":
                    return new EngineeringCalcProfile(
                        "pue_legacy_380",
                        "ПУЭ-7 (380/220В)",
                        380.0,
                        220.0,
                        0.0175,
                        0.0282,
                        0.85,
                        5.0);

                case "nec_us_480":
                case "nec_480":
                    return new EngineeringCalcProfile(
                        "nec_us_480",
                        "NEC / ANSI C84.1 (480/120V)",
                        480.0,
                        120.0,
                        0.0175,
                        0.0282,
                        0.85,
                        5.0);

                default:
                    throw new ArgumentException($"unknown_calc_profile: {profileId}");
            }
        }

        public static (double DeltaUV, double DeltaUPct) ComputeVoltageDrop(
            double currentA,
            double lengthM,
            double sectionMm2,
            double voltageV,
            int phases,
            double cosPhi,
            double rho)
        {
            double factor = phases == 3 ? Math.Sqrt(3.0) : 2.0;
            double deltaUV = factor * currentA * (rho * lengthM / sectionMm2) * cosPhi;
            double deltaUPct = (deltaUV / voltageV) * 100.0;
            return (deltaUV, deltaUPct);
        }
    }
}
