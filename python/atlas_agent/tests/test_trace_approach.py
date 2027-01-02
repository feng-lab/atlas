import unittest

try:
    import numpy as np
    from atlas_agent.trace_approach import sample_trace_approach
except ModuleNotFoundError as exc:
    if exc.name not in {"numpy", "scipy"}:
        raise
    np = None


@unittest.skipIf(np is None, "Trace measurements require NumPy")
class TraceApproachTest(unittest.TestCase):
    def setUp(self):
        self.inputs = {
            "parent_xyzr": np.array([[0, 0, 0, 2], [20, 0, 0, 2]], float),
            "candidate_xyz": np.array([[2, 0, 0], [12, 1, 0], [12, 7, 0]], float),
            "seed_xyz": [12, 5, 0],
            "spacing_xyz": [1, 1, 2],
            "step": 0.25,
        }

    def sample(self, **overrides):
        return sample_trace_approach(**(self.inputs | overrides))

    def test_walk_from_seed_in_both_directions(self):
        parent = self.inputs["parent_xyzr"]
        candidate = self.inputs["candidate_xyz"]
        parent.flags.writeable = candidate.flags.writeable = False
        for i in (1, -1):
            for j in (1, -1):
                q = self.sample(candidate_xyz=candidate[::i], parent_xyzr=parent[::j])
                k = q.first_contact
                self.assertIsNotNone(k)
                self.assertNotEqual(k, q.distance.argmin())
                np.testing.assert_allclose(q.parent_xyz[k], [12, 0, 0])
                np.testing.assert_allclose(q.candidate_xyz[k], [12, 2, 0])
                self.assertAlmostEqual(q.parent_arc[k], 12 if j == 1 else 8)
                self.assertAlmostEqual(
                    abs(q.candidate_arc[k] - q.candidate_arc[q.seed_index]), 3
                )
                self.assertLessEqual(np.max(np.diff(q.candidate_arc)), 0.25 + 1e-12)

    def test_seed_projection_splits_an_edge_and_preserves_corners(self):
        q = self.sample(seed_xyz=[14, 4.2, 1], step=50)
        np.testing.assert_allclose(
            q.candidate_xyz, [[2, 0, 0], [12, 1, 0], [12, 4.2, 0], [12, 7, 0]]
        )
        self.assertEqual(q.seed_index, 2)
        self.assertEqual(q.first_contact, 1)

    def test_taper_and_anisotropic_projection(self):
        q = self.sample(
            parent_xyzr=[[0, 0, 0, 1], [6, 0, 4, 6]],
            candidate_xyz=[[6, 0, 0], [6, 1, 0]],
            seed_xyz=[6, 0, 0],
        )
        # Physical axis (6,0,8) has length ten. The seed projects to t=0.36.
        self.assertAlmostEqual(q.parent_arc[0], 3.6)
        self.assertAlmostEqual(q.distance[0], 4.8)
        self.assertAlmostEqual(q.parent_radius[0], 2.8)
        np.testing.assert_allclose(q.parent_xyz[0], [2.16, 0, 1.44])
        self.assertIsNone(q.first_contact)

    def test_a_crossing_in_projection_can_have_a_depth_gap(self):
        q = self.sample(candidate_xyz=[[10, 8, 2], [10, -8, 2]], seed_xyz=[10, 6, 2])
        self.assertIsNone(q.first_contact)
        self.assertAlmostEqual(q.distance.min(), 4)
        np.testing.assert_allclose(q.parent_xyz[q.distance.argmin()], [10, 0, 0])

    def test_multiple_contacts_and_seed_inside(self):
        path = [[5, 0, 0], [5, 6, 0], [14, 6, 0], [14, 0, 0]]
        q = self.sample(candidate_xyz=path, seed_xyz=[11, 6, 0])
        self.assertEqual(q.parent_arc[q.first_contact], 14)
        q = self.sample(candidate_xyz=path, seed_xyz=[5, 1, 0])
        self.assertEqual(q.first_contact, q.seed_index)

    def test_sampling_can_miss_a_short_contact(self):
        kw = {"candidate_xyz": [[6, -3, 0], [6, 3, 0]], "seed_xyz": [6, -3, 0]}
        self.assertIsNone(self.sample(**kw, step=7).first_contact)
        self.assertIsNotNone(self.sample(**kw, step=1).first_contact)

    def test_oblique_endpoint_and_units(self):
        for scale in (1.0, 1e-16, 1e-180):
            q = self.sample(
                parent_xyzr=[[0, 0, 0, scale], [3, 5, 1, 2 * scale]],
                candidate_xyz=[[3, 8, 1], [3, 5, 1]],
                seed_xyz=[3, 5, 1],
                spacing_xyz=[scale] * 3,
                step=scale,
            )
            self.assertEqual(q.distance[-1], 0)
            self.assertEqual(q.first_contact, len(q.distance) - 1)
            np.testing.assert_allclose(q.parent_xyz[-1], [3, 5, 1])

    def test_contact_at_exact_step_in_physical_units(self):
        for scale in (1.0, 0.1, 0.2):
            for gap, expected in [(0, 6), (1e-9, 7)]:
                r = scale * (1 - gap)
                q = self.sample(
                    candidate_xyz=[[0, 7, 0], [0, 0, 0]],
                    parent_xyzr=[[-5, 0, 0, r], [5, 0, 0, r]],
                    seed_xyz=[0, 7, 0],
                    spacing_xyz=[scale] * 3,
                    step=scale,
                )
                self.assertEqual(len(q.distance), 8)
                self.assertEqual(q.first_contact, expected)

    def test_invalid(self):
        for key, value in [
            ("candidate_xyz", [[1, 2, 3]]),
            ("candidate_xyz", [[1, 2, 3]] * 2),
            ("parent_xyzr", [[1, 2, 3, 1]] * 2),
            ("parent_xyzr", [[1, 2, 3, 0], [2, 2, 3, 1]]),
            ("seed_xyz", [1, 2]),
            ("seed_xyz", [np.inf, 2, 3]),
            ("seed_xyz", np.array([1, 2, 3 + 1j])),
            ("spacing_xyz", [1, 0, 1]),
            ("step", 0),
            ("step", np.nan),
            ("step", [1]),
        ]:
            with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                self.sample(**{key: value})
