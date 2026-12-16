using System;
using System.IO;
using System.Security.Cryptography;
using AiDwgCore.Core;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class DwgContractCompatibilityTests
    {
        private static string ComputeSha256(string path)
        {
            using (var sha = SHA256.Create())
            using (var fs = File.OpenRead(path))
            {
                return BitConverter.ToString(sha.ComputeHash(fs)).Replace("-", "").ToLowerInvariant();
            }
        }

        public static void RunAll(string workDir, string sampleDwgPath)
        {
            void Assert(bool cond, string message)
            {
                if (!cond)
                    throw new InvalidOperationException("CONTRACT COMPAT FAILED: " + message);
            }

            var cache = new DocumentSessionCache(4);

            // 1. Capabilities handshake reports version 1.0, schema_version 1, read_ops & write_ops
            var caps = Program.DispatchWithCache(new JObject { ["op"] = "capabilities" }, cache);
            Assert(caps.Value<string>("protocol_version") == "1.0", "Missing protocol_version=1.0");
            Assert(caps.Value<int>("schema_version") == 1, "Missing schema_version=1");
            Assert((caps["read_ops"] as JArray)?.Count >= 5, "Expected populated read_ops");
            Assert((caps["write_ops"] as JArray)?.Count >= 5, "Expected populated write_ops");

            // 2. Reading with unknown optional fields succeeds cleanly without side effects
            var inspWithUnknown = Program.DispatchWithCache(new JObject
            {
                ["op"] = "inspect",
                ["file_path"] = sampleDwgPath,
                ["future_optional_hint"] = "v2",
                ["extra_client_meta"] = new JObject { ["client"] = "ref_v2" }
            }, cache);
            Assert(inspWithUnknown["blocks"] is JArray, "inspect must return blocks[] array");

            var insertsWithUnknown = Program.DispatchWithCache(new JObject
            {
                ["op"] = "inspect_block_inserts",
                ["file_path"] = sampleDwgPath,
                ["future_optional_flag"] = true
            }, cache);
            Assert(insertsWithUnknown["block_inserts"] is JArray, "inspect_block_inserts must return block_inserts[] array");

            // 3. Unknown write op and unknown write action are rejected BEFORE touching disk or creating files
            string compatDir = Path.Combine(workDir, "f05_compat");
            Directory.CreateDirectory(compatDir);
            string srcCopy = Path.Combine(compatDir, "compat_source.dwg");
            File.Copy(sampleDwgPath, srcCopy, overwrite: true);
            string origSha = ComputeSha256(srcCopy);
            string forbiddenOut = Path.Combine(compatDir, "should_not_exist.dwg");

            bool unknownOpThrew = false;
            try
            {
                Program.DispatchWithCache(new JObject
                {
                    ["op"] = "write_future_v9",
                    ["file_path"] = srcCopy,
                    ["output_path"] = forbiddenOut
                }, cache);
            }
            catch (ArgumentException)
            {
                unknownOpThrew = true;
            }
            Assert(unknownOpThrew, "Unknown write op write_future_v9 must throw ArgumentException");
            Assert(!File.Exists(forbiddenOut), "Unknown write op must create zero output files");
            Assert(ComputeSha256(srcCopy) == origSha, "Unknown write op must preserve source SHA-256");

            bool unknownActionThrew = false;
            try
            {
                Program.DispatchWithCache(new JObject
                {
                    ["op"] = "modify_geometry",
                    ["file_path"] = srcCopy,
                    ["output_path"] = forbiddenOut,
                    ["operations"] = new JArray
                    {
                        new JObject { ["action"] = "unsupported_write_v9" }
                    }
                }, cache);
            }
            catch (ArgumentException)
            {
                unknownActionThrew = true;
            }
            Assert(unknownActionThrew, "Unknown modify_geometry action unsupported_write_v9 must throw ArgumentException");
            Assert(!File.Exists(forbiddenOut), "Unknown write action must create zero output files");
            Assert(ComputeSha256(srcCopy) == origSha, "Unknown write action must preserve source SHA-256");
        }
    }
}
