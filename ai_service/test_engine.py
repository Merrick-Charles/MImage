import tempfile
import threading
import unittest
from pathlib import Path

import numpy as np

from ai_service.engine import Sidecar


class FakeEncoder:
    dimension = 3
    profile = "test-v1"

    def encode(self, path):
        return np.asarray([float(x) for x in path.read_text().split(',')], dtype=np.float32)


class SidecarTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.db = self.root / 'index.db'
        self.a = self.root / 'a.txt'
        self.b = self.root / 'b.txt'
        self.a.write_text('1,0,0')
        self.b.write_text('0,1,0')
        self.sidecar = Sidecar(self.db, 'catalog-one', FakeEncoder())

    def tearDown(self):
        self.sidecar.close()
        self.tmp.cleanup()

    def test_recovery_filter_revision_and_delete(self):
        s = self.sidecar
        s.enqueue(1, str(self.a), '1')
        s.enqueue(2, str(self.b), '1')
        self.assertTrue(s.process_one())
        with s.db:
            s.db.execute("UPDATE jobs SET state='running' WHERE item_id=2")
        s.close()
        self.sidecar = s = Sidecar(self.db, 'catalog-one', FakeEncoder())
        self.assertTrue(s.process_one())
        self.assertEqual([h['item_id'] for h in s.search_item(1, 2)], [1, 2])
        self.assertEqual([h['item_id'] for h in s.search_item(1, 2, [2])], [2])
        s.enqueue(1, str(self.b), '2')
        with self.assertRaises(KeyError):
            s.search_item(1, 2)
        self.assertTrue(s.process_one())
        s.delete(2)
        self.assertEqual([h['item_id'] for h in s.search_item(1, 2)], [1])

    def test_no_cross_catalog_and_model_change(self):
        self.sidecar.enqueue(1, str(self.a), '1')
        self.sidecar.process_one()
        self.sidecar.close()
        with self.assertRaises(ValueError):
            Sidecar(self.db, 'catalog-two', FakeEncoder())
        encoder = FakeEncoder()
        encoder.profile = 'test-v2'
        self.sidecar = Sidecar(self.db, 'catalog-one', encoder)
        with self.assertRaises(KeyError):
            self.sidecar.search_item(1, 1)
        self.assertEqual(self.sidecar.status()['jobs']['pending'], 1)

    def test_changed_job_during_inference_is_not_published(self):
        started = threading.Event()
        resume = threading.Event()
        class Slow(FakeEncoder):
            def encode(self, path):
                started.set()
                self.assert_resume = resume.wait(5)
                return super().encode(path)
        self.sidecar.encoder = Slow()
        self.sidecar.enqueue(1, str(self.a), 'old')
        thread = threading.Thread(target=self.sidecar.process_one)
        thread.start()
        self.assertTrue(started.wait(5))
        self.sidecar.enqueue(1, str(self.b), 'new')
        resume.set()
        thread.join(5)
        self.assertFalse(thread.is_alive())
        with self.assertRaises(KeyError):
            self.sidecar.search_item(1, 1)
        self.sidecar.process_one()
        self.assertEqual(self.sidecar.status()['jobs']['done'], 1)

    def test_failed_item_does_not_shift_other_ids(self):
        self.sidecar.enqueue(1, str(self.root / 'missing'), '1')
        self.sidecar.enqueue(2, str(self.a), '1')
        self.sidecar.process_one()
        self.sidecar.process_one()
        self.assertEqual(self.sidecar.status()['jobs'], {'done': 1, 'failed': 1})
        self.assertEqual(self.sidecar.search_item(2, 2)[0]['item_id'], 2)

    def test_pause_survives_restart_and_failed_job_retries(self):
        self.sidecar.set_paused(True)
        self.sidecar.enqueue(1, str(self.root / 'missing'), '1')
        self.assertFalse(self.sidecar.process_one())
        self.sidecar.close()
        self.sidecar = Sidecar(self.db, 'catalog-one', FakeEncoder())
        self.assertTrue(self.sidecar.status()['paused'])
        self.sidecar.set_paused(False)
        self.assertTrue(self.sidecar.process_one())
        self.assertEqual(self.sidecar.status()['errors'][0]['item_id'], 1)
        (self.root / 'missing').write_text('1,0,0')
        self.assertEqual(self.sidecar.retry_failed(), 1)
        self.assertTrue(self.sidecar.process_one())
        self.assertEqual(self.sidecar.status()['jobs']['done'], 1)

    def test_changed_source_before_work_must_be_resubmitted(self):
        self.sidecar.enqueue(1, str(self.a), 'old')
        self.a.write_text('0,1,0,0')
        self.sidecar.process_one()
        self.assertEqual(self.sidecar.status()['jobs']['failed'], 1)
        with self.assertRaises(KeyError):
            self.sidecar.search_item(1, 1)

    def test_sidecar_has_one_owner(self):
        with self.assertRaises(RuntimeError):
            Sidecar(self.db, 'catalog-one', FakeEncoder())


if __name__ == '__main__':
    unittest.main()
