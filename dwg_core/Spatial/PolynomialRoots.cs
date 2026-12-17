using System;
using System.Collections.Generic;

namespace AiDwgCore.Spatial
{
    internal static class PolynomialRoots
    {
        // Degree <= 4. Derivative roots partition [-1,1] into monotone intervals.
        // Test the partitions themselves as well, since even multiplicities do not change sign.
        internal static List<double> InUnitInterval(double[] coefficients)
        {
            int degree = coefficients.Length - 1;
            var roots = new List<double>(degree);
            while (degree > 0 && coefficients[degree] == 0) degree--;
            if (degree == 0) return roots;
            if (degree == 1)
            {
                double root = -coefficients[0] / coefficients[1];
                if (root >= -1 && root <= 1) roots.Add(root);
                return roots;
            }
            double Value(double x)
            {
                double value = coefficients[degree];
                for (int j = degree - 1; j >= 0; j--) value = value * x + coefficients[j];
                return value;
            }
            double scale = Math.Abs(coefficients[0]);
            var derivative = new double[degree];
            for (int i = 1; i <= degree; i++)
            {
                derivative[i - 1] = i * coefficients[i];
                scale += Math.Abs(coefficients[i]);
            }
            var divisions = InUnitInterval(derivative);
            divisions.Add(1);
            double left = -1, fLeft = Value(left);
            double zero = 8e-15 * scale;
            if (Math.Abs(fLeft) <= zero) roots.Add(left);
            foreach (double right in divisions)
            {
                if (right <= left) continue;
                double fRight = Value(right);
                if (Math.Abs(fRight) <= zero) roots.Add(right);
                else if (Math.Abs(fLeft) > zero && (fLeft < 0) != (fRight < 0))
                {
                    double lo = left, hi = right;
                    for (int i = 0; i < 56; i++)
                    {
                        double mid = (lo + hi) * .5;
                        if (lo == mid || hi == mid) break;
                        double f = Value(mid);
                        if (f == 0) { lo = hi = mid; break; }
                        if ((f < 0) == (fLeft < 0)) lo = mid;
                        else hi = mid;
                    }
                    roots.Add((lo + hi) * .5);
                }
                left = right;
                fLeft = fRight;
            }
            return roots;
        }
    }
}
