"""Negative contracts for the fixed 0.11.0 retained-test admission; no CI/network/build."""
import copy
import unittest
from recovery_0110 import SOURCE, PRODUCER, validate_paths, validate_producer, validate_test_log


def original_log(failed='reader.portals_document', line=167):
    chunks=[]
    for i in range(1,88):
        name=failed if i==40 else 'reader.synthetic_'+str(i)
        status='Test Failed.' if i==40 else 'Test Passed.'
        output='SDK document check failed at line '+str(line) if i==40 else 'ok'
        chunks.append(f'{i}/87 Testing: {name}\n{output}\n{status}\n')
    return ''.join(chunks)


def original_producer():
    run=dict(id=PRODUCER,head_sha=SOURCE,run_attempt=1,event='workflow_dispatch',path='.github/workflows/release.yml',status='completed',conclusion='failure')
    jobs={'jobs':[]}
    for osname,platform in [('windows-2022','windows'),('ubuntu-24.04','linux')]:
        for config in ('Debug','Release'):
            jobs['jobs'].append(dict(name=f'native ({osname}, {platform}, {config})',conclusion='failure',steps=[
                dict(name='Build',conclusion='success'),dict(name='Full CTest',conclusion='failure'),
                dict(name='Retain raw build and packaging inputs',conclusion='success')]))
    return run,jobs


class RecoveryAdmission(unittest.TestCase):
    def test_exact_failed_fixture_keeps_86_original_passes(self):
        result=validate_test_log(original_log())
        self.assertEqual(result['passed_count'],86)
        self.assertEqual(result['failed_names'],['reader.portals_document'])

    def test_other_failure_or_diagnostic_is_rejected(self):
        for log in [original_log('reader.library'),original_log(line=168),original_log().replace('ok\nTest Passed.','bad\nTest Failed.',1)]:
            with self.subTest(log=log[:80]),self.assertRaises(ValueError):validate_test_log(log)

    def test_missing_duplicate_or_ambiguous_test_is_rejected(self):
        text=original_log()
        for log in [text.replace('87/87 Testing:','88/87 Testing:'),text.replace('reader.synthetic_87','reader.synthetic_86'),text+'1/87 Testing: extra\nTest Passed.\n',text.replace('Test Passed.','Test Failed.\nTest Passed.',1)]:
            with self.subTest(log=log[:80]),self.assertRaises(ValueError):validate_test_log(log)

    def test_only_exact_failed_producer_profiles_are_admitted(self):
        run,jobs=original_producer();self.assertEqual(len(validate_producer(run,jobs)['profiles']),4)
        for field,value in [('head_sha','0'*40),('run_attempt',2),('status','in_progress'),('conclusion','success'),('id',0)]:
            changed=dict(run);changed[field]=value
            with self.subTest(field=field),self.assertRaises(ValueError):validate_producer(changed,jobs)
        for mode in ('missing','build-failure','extra-failure','no-runtime'):
            changed=copy.deepcopy(jobs)
            if mode=='missing':changed['jobs'].pop()
            elif mode=='build-failure':changed['jobs'][0]['steps'][0]['conclusion']='failure'
            elif mode=='extra-failure':changed['jobs'][0]['steps'].append(dict(name='unexpected',conclusion='failure'))
            else:changed['jobs'][0]['steps'][-1]['conclusion']='skipped'
            with self.subTest(mode=mode),self.assertRaises(ValueError):validate_producer(run,changed)

    def test_product_and_dependency_changes_are_rejected(self):
        base=['tests/portals_document_tests.cpp','tools/ci/recovery_0110.py']
        validate_paths(base)
        for extra in ['CMakeLists.txt','src/render/native_graphics.cpp','cmake/Dependencies.cmake','tests/unreviewed.cpp']:
            with self.subTest(extra=extra),self.assertRaises(ValueError):validate_paths(base+[extra])
        with self.assertRaises(ValueError):validate_paths([])


if __name__=='__main__':unittest.main()
