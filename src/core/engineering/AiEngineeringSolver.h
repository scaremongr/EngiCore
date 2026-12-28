#ifndef AIENGINEERINGSOLVER_H
#define AIENGINEERINGSOLVER_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QString>

/// Pure C++20 sandboxed deterministic engineering calculation notebook engine (W3-12).
/// - Zero filesystem, network, process, or Python access.
/// - Enforces strict step, memory, recursion, matrix-size, and wall-clock time budgets (<= 2000 ms default).
/// - Supports multi-line scripts with variables, user functions, inline lambdas, if/else, while/for loops,
///   vectors and matrices, Gaussian elimination with partial pivoting (`solve_linear`),
///   Brent root finding on a sign change (`solve_root`), tabular aggregations, assertions, and
///   full SI dimensional algebra `[L, M, T, I, Theta, N]` with unit literals (`12.5_kN`, `4200_mm`)
///   and conversion (`to(x, "kN*m")` / `x.to("kN*m")`).
class AICORE_EXPORT AiEngineeringSolver
{
public:
    struct Limits
    {
        qint64 maxSteps = 200000;
        qint64 maxTimeMs = 2000;
        int maxMatrixDim = 200;
        int maxMemoryItems = 50000;
        int maxRecursionDepth = 64;
        Limits() = default;
    };

    /// Evaluates a calculation notebook script with optional pre-populated `inputs` JSON object
    /// and returns a structured verifiable protocol:
    ///   { ok, inputs, steps, results, assertions, all_assertions_passed,
    ///     elapsed_ms, steps_executed, markdown_report, [error, line] }.
    static QJsonObject evaluateScript(const QString &script,
                                      const QJsonObject &inputs,
                                      const Limits &limits);
    static QJsonObject evaluateScript(const QString &script,
                                      const QJsonObject &inputs = QJsonObject())
    {
        return evaluateScript(script, inputs, Limits());
    }

    /// Tool-level wrapper accepting { script|code, inputs?, max_time_ms?, max_steps? }.
    /// Returns AiEngineeringTools-compatible envelope: { ok: true, result: {...} } or { ok: false, error, result }.
    static QJsonObject execute(const QJsonObject &args);
};

#endif // AIENGINEERINGSOLVER_H
