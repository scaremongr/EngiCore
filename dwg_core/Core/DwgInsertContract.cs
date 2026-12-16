using System;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    /// <summary>
    /// Versioned contract constants and independent schema validator for structured DWG block insert inspection (B01).
    /// Must remain synchronized with AiDeliverableEngine::validateDwgInspectPayloadForAudit and AiTestFixtures.
    /// </summary>
    internal static class DwgInsertContract
    {
        public const int SchemaVersion = 1;
        public const int ContractVersion = 1;

        public const int DefaultChatMaxBlocks = 200;
        public const int DefaultChatMaxInserts = 200;
        public const int DefaultFullPageSize = 1000;
        public const int DefaultFullMaxBlocks = 2000;
        public const int MaxPageSize = 5000;
        public const int DefaultMaxScanInserts = 50000;
        public const int MaxScanInsertsCap = 200000;

        public static bool ValidateInspectResult(JObject payload, out string error)
        {
            error = null;
            if (payload == null)
            {
                error = "Inspect result JSON is null.";
                return false;
            }

            int? sv = payload.Value<int?>("schema_version");
            if (sv != SchemaVersion)
            {
                error = $"Invalid schema_version: expected {SchemaVersion}, got '{payload["schema_version"]}'.";
                return false;
            }
            int? cv = payload.Value<int?>("contract_version");
            if (cv != ContractVersion)
            {
                error = $"Invalid contract_version: expected {ContractVersion}, got '{payload["contract_version"]}'.";
                return false;
            }

            if (!(payload["source"] is JObject srcObj))
            {
                error = "Missing 'source' object.";
                return false;
            }
            if (srcObj["file_path"] == null || string.IsNullOrWhiteSpace(srcObj.Value<string>("file_name")) ||
                string.IsNullOrWhiteSpace(srcObj.Value<string>("sha256")))
            {
                error = "Source metadata must contain file_path, file_name, and sha256.";
                return false;
            }

            if (!(payload["blocks"] is JArray blocksArr))
            {
                error = "Missing 'blocks' array.";
                return false;
            }
            foreach (var tok in blocksArr)
            {
                if (!(tok is JObject bo))
                {
                    error = "Element in 'blocks' must be an object.";
                    return false;
                }
                string name = bo.Value<string>("name");
                string blockName = bo.Value<string>("block_name");
                string space = bo.Value<string>("space");
                int? cnt = bo.Value<int?>("count");
                if (string.IsNullOrWhiteSpace(name) || string.IsNullOrWhiteSpace(blockName) ||
                    bo["layer"] == null || bo["layout"] == null ||
                    (space != "ModelSpace" && space != "PaperSpace") ||
                    bo["is_paper_space"] == null || bo["is_xref"] == null ||
                    !cnt.HasValue || cnt.Value < 1 || !(bo["insert_handles"] is JArray))
                {
                    error = $"Malformed group element in 'blocks': {bo.ToString(Newtonsoft.Json.Formatting.None)}";
                    return false;
                }
            }

            if (!(payload["block_inserts"] is JArray insertsArr))
            {
                error = "Missing 'block_inserts' array.";
                return false;
            }
            foreach (var tok in insertsArr)
            {
                if (!(tok is JObject io))
                {
                    error = "Element in 'block_inserts' must be an object.";
                    return false;
                }
                string id = io.Value<string>("insert_id");
                string handle = io.Value<string>("handle");
                string name = io.Value<string>("name");
                string blockName = io.Value<string>("block_name");
                string space = io.Value<string>("space");
                string sourceKind = io.Value<string>("source_kind");
                if (string.IsNullOrWhiteSpace(id) || string.IsNullOrWhiteSpace(handle) ||
                    string.IsNullOrWhiteSpace(name) || string.IsNullOrWhiteSpace(blockName) ||
                    io["layer"] == null || io["layout"] == null ||
                    (space != "ModelSpace" && space != "PaperSpace") ||
                    io["is_paper_space"] == null || !(io["attributes"] is JObject) ||
                    (sourceKind != "host" && sourceKind != "xref") || io["source_file"] == null)
                {
                    error = $"Malformed insert element in 'block_inserts': {io.ToString(Newtonsoft.Json.Formatting.None)}";
                    return false;
                }
            }

            if (!(payload["pagination"] is JObject pag))
            {
                error = "Missing 'pagination' object.";
                return false;
            }
            foreach (var reqInt in new[] { "offset", "page_size", "total_inserts", "returned_inserts" })
            {
                if (pag[reqInt] == null)
                {
                    error = $"Missing '{reqInt}' in pagination.";
                    return false;
                }
            }
            if (pag["has_more"] == null || pag["next_offset"] == null)
            {
                error = "Missing 'has_more' or 'next_offset' in pagination.";
                return false;
            }
            bool hasMore = pag.Value<bool>("has_more");

            if (!(payload["completeness"] is JObject comp))
            {
                error = "Missing 'completeness' object.";
                return false;
            }
            foreach (var reqBool in new[] { "complete", "blocks_complete", "inserts_complete", "xrefs_resolved", "scan_limit_hit" })
            {
                if (comp[reqBool] == null)
                {
                    error = $"Missing '{reqBool}' in completeness.";
                    return false;
                }
            }
            if (!(comp["unresolved_xrefs"] is JArray) || !(comp["reasons"] is JArray))
            {
                error = "Missing 'unresolved_xrefs' or 'reasons' array in completeness.";
                return false;
            }

            bool complete = comp.Value<bool>("complete");
            bool blocksTruncated = payload.Value<bool>("blocks_truncated");
            bool insertsTruncated = payload.Value<bool>("inserts_truncated");
            bool scanLimitHit = comp.Value<bool>("scan_limit_hit");
            bool xrefsResolved = comp.Value<bool>("xrefs_resolved");
            if (complete && (blocksTruncated || insertsTruncated || hasMore || scanLimitHit || !xrefsResolved))
            {
                error = "Dishonest completeness: complete=true despite truncation, has_more, scan_limit_hit, or unresolved xrefs.";
                return false;
            }

            return true;
        }
    }
}
