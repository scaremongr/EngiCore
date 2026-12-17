namespace AiDwgCore.Core
{
    /// <summary>
    /// Canonical language-neutral message codes emitted by AiDwgCore (INT05)
    /// so C++/Qt AiLocalizationCatalog can localize diagnostics cleanly without string scraping.
    /// </summary>
    internal static class MessageCatalog
    {
        public const string CadOk = "cad.ok";
        public const string CadUnitConverted = "cad.unit.converted";
        public const string CadErrorInvalidRequest = "cad.error.invalid_request";
        public const string CadErrorFileNotFound = "cad.error.file_not_found";
        public const string CadErrorUnknownUnit = "cad.error.unknown_unit";
        public const string CadErrorAmbiguousUnit = "cad.error.ambiguous_unit";
        public const string CadErrorIncompatibleDimension = "cad.error.incompatible_dimension";
        public const string CadErrorAbsoluteZeroViolation = "cad.error.absolute_zero_violation";
        public const string CadErrorUnsupportedOperation = "cad.error.unsupported_operation";
    }
}
