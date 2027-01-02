# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Fixed measurement implementations selected by phase, never by a file path."""

from . import BenchError, measurements, platform_workloads

PHASES = measurements.PHASES + platform_workloads.PHASES


def implementation(phase):
    if phase in platform_workloads.PHASES:
        return platform_workloads
    if phase in measurements.PHASES:
        return measurements
    raise BenchError('Unknown fixed measurement phase')


def audit_measurements(directory, target, profile, phase, sampled=None):
    if phase == "overhead" and sampled is not None:
        return platform_workloads.audit_measurements(directory, target, profile, phase, sampled=sampled)
    return implementation(phase).audit_measurements(directory, target, profile, phase)
